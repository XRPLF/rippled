#pragma once

#include <xrpld/overlay/Peer.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/net/IPAddress.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/utility/PropertyStream.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/server/Handoff.h>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <xrpl.pb.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace boost::asio::ssl {
class context;
}  // namespace boost::asio::ssl

namespace xrpl {

class STTx;

/**
 * Manages the set of connected peers.
 */
class Overlay : public beast::PropertyStream::Source
{
protected:
    using SocketType = boost::beast::tcp_stream;
    using StreamType = boost::beast::ssl_stream<SocketType>;

    // VFALCO NOTE The requirement of this constructor is an
    //             unfortunate problem with the API for
    //             PropertyStream
    Overlay() : beast::PropertyStream::Source("peers")
    {
    }

public:
    enum class Promote { Automatic, Never, Always };

    struct Setup
    {
        explicit Setup() = default;

        std::shared_ptr<boost::asio::ssl::context> context;
        beast::ip::Address publicIp;
        int ipLimit = 0;
        std::uint32_t crawlOptions = 0;
        std::optional<std::uint32_t> networkID;
        bool vlEnabled = true;
        bool verifyEndpoints = true;
    };

    using PeerSequence = std::vector<std::shared_ptr<Peer>>;

    ~Overlay() override = default;

    virtual void
    start()
    {
    }

    virtual void
    stop()
    {
    }

    /**
     * Conditionally accept an incoming HTTP request.
     */
    virtual Handoff
    onHandoff(
        std::unique_ptr<StreamType>&& bundle,
        HttpRequestType&& request,
        boost::asio::ip::tcp::endpoint remoteAddress) = 0;

    /**
     * Establish a peer connection to the specified endpoint.
     * The call returns immediately, the connection attempt is
     * performed asynchronously.
     */
    virtual void
    connect(beast::ip::Endpoint const& address) = 0;

    /**
     * Returns the maximum number of peers we are configured to allow.
     */
    virtual int
    limit() = 0;

    /**
     * Returns the number of active peers.
     * Active peers are only those peers that have completed the
     * handshake and are using the peer protocol.
     */
    [[nodiscard]] virtual std::size_t
    size() const = 0;

    /**
     * Return diagnostics on the status of all peers.
     * @deprecated This is superseded by PropertyStream
     */
    virtual json::Value
    json() = 0;

    /**
     * Returns a sequence representing the current list of peers.
     * The snapshot is made at the time of the call.
     */
    [[nodiscard]] virtual PeerSequence
    getActivePeers() const = 0;

    /**
     * Calls the checkTracking function on each peer
     * @param index the value to pass to the peer's checkTracking function
     */
    virtual void
    checkTracking(std::uint32_t index) = 0;

    /**
     * Returns the peer with the matching short id, or null.
     */
    [[nodiscard]] virtual std::shared_ptr<Peer>
    findPeerByShortID(Peer::ID const& id) const = 0;

    /**
     * Returns the peer with the matching public key, or null.
     */
    virtual std::shared_ptr<Peer>
    findPeerByPublicKey(PublicKey const& pubKey) = 0;

    /**
     * Broadcast a proposal.
     */
    virtual void
    broadcast(protocol::TMProposeSet const& m) = 0;

    /**
     * Broadcast a validation.
     */
    virtual void
    broadcast(protocol::TMValidation const& m) = 0;

    /**
     * Relay a proposal.
     * @param m the serialized proposal
     * @param uid the id used to identify this proposal
     * @param validator The pubkey of the validator that issued this proposal
     * @return the set of peers which have already sent us this proposal
     */
    virtual std::set<Peer::ID>
    relay(protocol::TMProposeSet const& m, UInt256 const& uid, PublicKey const& validator) = 0;

    /**
     * Relay a validation.
     * @param message the serialized validation
     * @param uid the id used to identify this validation
     * @param validator The pubkey of the validator that issued this validation
     * @param isTrusted Whether this node trusts the validator. The relayed
     *     copies are counted as untrusted validation traffic when it does not.
     * @return the set of peers which have already sent us this validation
     */
    virtual std::set<Peer::ID>
    relay(
        protocol::TMValidation const& message,
        UInt256 const& uid,
        PublicKey const& validator,
        bool isTrusted) = 0;

    /**
     * Relay a transaction. If the tx reduce-relay feature is enabled then
     * randomly select peers to relay to and queue transaction's hash
     * for the rest of the peers.
     *
     * Nothing is sent, and no hash is queued, if the transaction is a
     * pseudo-transaction.
     * @param hash transaction's hash
     * @param tx transaction's protocol message to relay
     * @param toSkip peers which have already seen this transaction
     */
    virtual void
    relay(
        UInt256 const& hash,
        protocol::TMTransaction const& tx,
        std::set<Peer::ID> const& toSkip) = 0;

    /**
     * Relay a transaction that the caller has already parsed, so that it is
     * not parsed again. Otherwise the same as the overload above, with the
     * hash taken from `tx`.
     * @param tx the parsed form of `m`
     * @param m transaction's protocol message to relay
     * @param toSkip peers which have already seen this transaction
     */
    virtual void
    relay(STTx const& tx, protocol::TMTransaction const& m, std::set<Peer::ID> const& toSkip) = 0;

    /**
     * Visit every active peer.
     *
     * The visitor must be invocable as:
     *     Function(std::shared_ptr<Peer> const& peer);
     *
     * @param f the invocable to call with every peer
     */
    template <class Function>
    void
    foreach(Function f) const
    {
        for (auto const& p : getActivePeers())
            f(p);
    }

    /**
     * Increment and retrieve counter for transaction job queue overflows.
     */
    virtual void
    incJqTransOverflow() = 0;
    [[nodiscard]] virtual std::uint64_t
    getJqTransOverflow() const = 0;

    /**
     * Increment and retrieve counters for total peer disconnects, and
     * disconnects we initiate for excessive resource consumption.
     */
    virtual void
    incPeerDisconnect() = 0;
    [[nodiscard]] virtual std::uint64_t
    getPeerDisconnect() const = 0;
    virtual void
    incPeerDisconnectCharges() = 0;
    [[nodiscard]] virtual std::uint64_t
    getPeerDisconnectCharges() const = 0;

    /**
     * Returns the ID of the network this server is configured for, if any.
     *
     * The ID is just a numerical identifier, with the IDs 0, 1 and 2 used to
     * identify the mainnet, the testnet and the devnet respectively.
     *
     * @return The numerical identifier configured by the administrator of the
     *         server. An unseated optional, otherwise.
     */
    [[nodiscard]] virtual std::optional<std::uint32_t>
    networkID() const = 0;

    /**
     * Returns tx reduce-relay metrics
     * @return json value of tx reduce-relay metrics
     */
    [[nodiscard]] virtual json::Value
    txMetrics() const = 0;
};

}  // namespace xrpl
