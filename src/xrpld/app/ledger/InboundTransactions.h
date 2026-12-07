#pragma once

#include <xrpld/overlay/Peer.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/beast/insight/Collector.h>
#include <xrpl/shamap/SHAMap.h>

#include <xrpl.pb.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

namespace xrpl {

class Application;

/**
 * Manages the acquisition and lifetime of transaction sets.
 */

class InboundTransactions
{
public:
    using ClockType = beast::AbstractClock<std::chrono::steady_clock>;

    InboundTransactions() = default;
    InboundTransactions(InboundTransactions const&) = delete;
    InboundTransactions&
    operator=(InboundTransactions const&) = delete;

    virtual ~InboundTransactions() = 0;

    /**
     * Find and return a transaction set, or nullptr if it is missing.
     *
     * @param setHash The transaction set ID (digest of the SHAMap root node).
     * @param acquire Whether to fetch the transaction set from the network if
     * it is missing.
     * @return The transaction set with ID setHash, or nullptr if it is
     * missing.
     */
    virtual std::shared_ptr<SHAMap>
    getSet(UInt256 const& setHash, bool acquire) = 0;

    /**
     * Whether a transaction set is being acquired from the network.
     *
     * @param setHash The transaction set ID (digest of the SHAMap root node).
     * @return Whether data for it is taken.
     */
    virtual bool
    isAcquiring(UInt256 const& setHash) = 0;

    /**
     * Add a transaction set from a LedgerData message.
     *
     * @param setHash The transaction set ID (digest of the SHAMap root node).
     * @param peer The peer that sent the message.
     * @param message The LedgerData message.
     * @param requested Whether it answers a request this node made of `peer`;
     *        only then is `peer` asked for more.
     */
    virtual void
    gotData(
        UInt256 const& setHash,
        std::shared_ptr<Peer> peer,
        std::shared_ptr<protocol::TMLedgerData> message,
        bool requested) = 0;

    /**
     * Add a transaction set.
     *
     * @param setHash The transaction set ID (should match set.getHash()).
     * @param set The transaction set.
     * @param acquired Whether this transaction set was acquired from a peer,
     * or constructed by ourself during consensus.
     */
    virtual void
    giveSet(UInt256 const& setHash, std::shared_ptr<SHAMap> const& set, bool acquired) = 0;

    /**
     * Informs the container if a new consensus round
     */
    virtual void
    newRound(std::uint32_t seq) = 0;

    virtual void
    stop() = 0;
};

std::unique_ptr<InboundTransactions>
makeInboundTransactions(
    Application& app,
    beast::insight::Collector::Ptr const& collector,
    std::function<void(std::shared_ptr<SHAMap> const&, bool)> gotSet);

}  // namespace xrpl
