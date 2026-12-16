#pragma once

#include <xrpl/beast/container/aged_unordered_map.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/peerfinder/Slot.h>
#include <xrpl/peerfinder/Types.h>
#include <xrpl/protocol/PublicKey.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace xrpl::peer_finder {

class SlotImp : public Slot
{
public:
    using Ptr = std::shared_ptr<SlotImp>;

    // inbound
    SlotImp(
        beast::ip::Endpoint const& localEndpoint,
        beast::ip::Endpoint remoteEndpoint,
        bool fixed,
        ClockType& clock);

    // outbound
    SlotImp(beast::ip::Endpoint remoteEndpoint, bool fixed, ClockType& clock);

    [[nodiscard]] bool
    inbound() const override
    {
        return inbound_;
    }

    [[nodiscard]] bool
    fixed() const override
    {
        return fixed_;
    }

    [[nodiscard]] bool
    reserved() const override
    {
        return reserved_;
    }

    [[nodiscard]] State
    state() const override
    {
        return state_;
    }

    [[nodiscard]] beast::ip::Endpoint const&
    remoteEndpoint() const override
    {
        return remoteEndpoint_;
    }

    [[nodiscard]] std::optional<beast::ip::Endpoint> const&
    localEndpoint() const override
    {
        return localEndpoint_;
    }

    [[nodiscard]] std::optional<PublicKey> const&
    publicKey() const override
    {
        return publicKey_;
    }

    /**
     * @return The text that starts each log line about this slot.
     */
    [[nodiscard]] std::string
    prefix() const
    {
        return "[" + getFingerprint(remoteEndpoint(), publicKey()) + "] ";
    }

    [[nodiscard]] std::optional<std::uint16_t>
    listeningPort() const override
    {
        std::uint32_t const value = listeningPort_;
        if (value == kUnknownPort)
            return std::nullopt;
        return value;
    }

    void
    setListeningPort(std::uint16_t port)
    {
        listeningPort_ = port;
    }

    void
    localEndpoint(beast::ip::Endpoint const& endpoint)
    {
        localEndpoint_ = endpoint;
    }

    void
    remoteEndpoint(beast::ip::Endpoint const& endpoint)
    {
        remoteEndpoint_ = endpoint;
    }

    void
    publicKey(PublicKey const& key)
    {
        publicKey_ = key;
    }

    void
    reserved(bool reserved)
    {
        reserved_ = reserved;
    }

    //--------------------------------------------------------------------------

    void
    state(State state);

    void
    activate(ClockType::time_point const& now);

    // "Memberspace"
    //
    // The set of all recent addresses that we have seen from this peer.
    // We try to avoid sending a peer the same addresses they gave us.
    //
    class RecentT
    {
    public:
        explicit RecentT(ClockType& clock);

        /**
         * Called for each valid endpoint received for a slot.
         * We also insert messages that we send to the slot to prevent
         * sending a slot the same address too frequently.
         */
        void
        insert(beast::ip::Endpoint const& ep, std::uint32_t hops);

        /**
         * Returns `true` if we should not send endpoint to the slot.
         */
        bool
        filter(beast::ip::Endpoint const& ep, std::uint32_t hops);

    private:
        void
        expire();

        friend class SlotImp;
        beast::AgedUnorderedMap<beast::ip::Endpoint, std::uint32_t> cache_;
    } recent;

    void
    expire()
    {
        recent.expire();
    }

private:
    bool const inbound_;
    bool const fixed_;
    bool reserved_;
    State state_;
    beast::ip::Endpoint remoteEndpoint_;
    std::optional<beast::ip::Endpoint> localEndpoint_;
    std::optional<PublicKey> publicKey_;

    static std::int32_t constexpr kUnknownPort = -1;
    std::atomic<std::int32_t> listeningPort_;

public:
    // DEPRECATED public data members

    // Tells us if we checked the connection. Outbound connections
    // are always considered checked since we successfully connected.
    bool checked;

    // Set to indicate if the connection can receive incoming at the
    // address advertised in mtENDPOINTS. Only valid if checked is true.
    bool canAccept;

    // Set to indicate that a connection check for this peer is in
    // progress. Valid always.
    bool connectivityCheckInProgress;

    // The time after which we will accept mtENDPOINTS from the peer
    // This is to prevent flooding or spamming. Receipt of mtENDPOINTS
    // sooner than the allotted time should impose a load charge.
    //
    ClockType::time_point whenAcceptEndpoints;
};

}  // namespace xrpl::peer_finder
