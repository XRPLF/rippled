// cspell:words milsec
#pragma once

#include <xrpld/core/Config.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/ReduceRelayCommon.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/hardened_hash.h>
#include <xrpl/basics/random.h>
#include <xrpl/beast/container/aged_unordered_map.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/protocol/PublicKey.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::reduce_relay {

template <typename ClockType>
class Slots;

/**
 * Peer's State
 */
enum class PeerState : uint8_t {
    Counting,   // counting messages
    Selected,   // selected to relay, counting if Slot in Counting
    Squelched,  // squelched, doesn't relay
};
/**
 * Slot's State
 */
enum class SlotState : uint8_t {
    Counting,  // counting messages
    Selected,  // peers selected, stop counting
};

template <typename Unit, typename TP>
Unit
epoch(TP const& t)
{
    return std::chrono::duration_cast<Unit>(t.time_since_epoch());
}

/**
 * Abstract class. Declares squelch and unsquelch handlers.
 * OverlayImpl inherits from this class. Motivation is
 * for easier unit tests to facilitate on the fly
 * changing callbacks.
 */
class SquelchHandler
{
public:
    virtual ~SquelchHandler() = default;
    /**
     * Squelch handler
     * @param validator Public key of the source validator
     * @param id Peer's id to squelch
     * @param duration Squelch duration
     */
    virtual void
    squelch(PublicKey const& validator, Peer::ID id, std::chrono::seconds duration) const = 0;
    /**
     * Unsquelch handler
     * @param validator Public key of the source validator
     * @param id Peer's id to unsquelch
     */
    virtual void
    unsquelch(PublicKey const& validator, Peer::ID id) const = 0;
};

/**
 * Slot is associated with a specific validator via validator's public key.
 * Slot counts messages from a validator, selects peers to be the source
 * of the messages, and communicates the peers to be squelched. Slot can be
 * in the following states: 1) Counting. This is the peer selection state
 * when Slot counts the messages and selects the peers; 2) Selected. Slot
 * doesn't count messages in Selected state. A message received from
 * unsquelched, disconnected peer, or idling peer may transition Slot to
 * Counting state.
 */
template <typename ClockType>
class Slot final
{
private:
    friend class Slots<ClockType>;
    using ID = Peer::ID;
    using time_point = ClockType::time_point;

    // a callback to report ignored squelches
    using IgnoredSquelchCallback = std::function<void()>;

    /**
     * Constructor
     * @param handler Squelch/Unsquelch implementation
     * @param journal Journal for logging
     * @param maxSelectedPeers the maximum number of peers to be selected as
     * validator message source
     */
    Slot(SquelchHandler const& handler, beast::Journal journal, uint16_t maxSelectedPeers)
        : lastSelected_(ClockType::now())
        , handler_(handler)
        , journal_(journal)
        , maxSelectedPeers_(maxSelectedPeers)
    {
    }

    /**
     * Update peer info. If the message is from a new
     * peer or from a previously expired squelched peer then switch
     * the peer's and slot's state to Counting. If time of last
     * selection round is > 2 * kMaxUnsquelchExpireDefault then switch the
     * slot's state to Counting. If the number of messages for the peer is >
     * kMinMessageThreshold then add peer to considered peers pool. If the
     * number of considered peers who reached kMaxMessageThreshold is
     * maxSelectedPeers_ then randomly select maxSelectedPeers_ from
     * considered peers, and call squelch handler for each peer, which is not
     * selected and not already in Squelched state. Set the state for those
     * peers to Squelched and reset the count of all peers. Set slot's state to
     * Selected. The squelch handler is called after the slot reached the
     * Selected state and the iteration over the peers is done, so a handler
     * that removes peers from the slot runs against a settled map. A peer is
     * notified only while the slot is still Selected and the peer is still
     * Squelched. Message count is not updated when the slot is in Selected
     * state.
     * @param validator Public key of the source validator
     * @param id Peer id which received the message
     * @param type  Message type (Validation and Propose Set only,
     *     others are ignored, future use)
     * @param callback A callback to report ignored squelches
     */
    void
    update(
        PublicKey const& validator,
        ID id,
        protocol::MessageType type,
        IgnoredSquelchCallback callback);

    /**
     * Handle peer deletion when a peer disconnects.
     * If the peer is in Selected state then
     * call unsquelch handler for every peer in squelched state and reset
     * every peer's state to Counting. Switch Slot's state to Counting.
     * @param validator Public key of the source validator
     * @param id Deleted peer id
     * @param erase If true then erase the peer. The peer is not erased
     *      when the peer when is idled. The peer is deleted when it
     *      disconnects
     */
    void
    deletePeer(PublicKey const& validator, ID id, bool erase);

    /**
     * Get the time of the last peer selection round
     */
    [[nodiscard]] time_point const&
    getLastSelected() const
    {
        return lastSelected_;
    }

    /**
     * Return number of peers in state
     */
    [[nodiscard]] std::uint16_t
    inState(PeerState state) const;

    /**
     * Return number of peers not in state
     */
    [[nodiscard]] std::uint16_t
    notInState(PeerState state) const;

    /**
     * Return Slot's state
     */
    [[nodiscard]] SlotState
    getState() const
    {
        return state_;
    }

    /**
     * Return selected peers
     */
    [[nodiscard]] std::set<ID>
    getSelected() const;

    /**
     * Get peers info. Return map of peer's state, count, squelch
     * expiration milsec, and last message time milsec.
     */
    [[nodiscard]] std::unordered_map<ID, std::tuple<PeerState, uint16_t, uint32_t, uint32_t>>
    getPeers() const;

    /**
     * Check if peers stopped relaying messages. If a peer is
     * selected peer then call unsquelch handler for all
     * currently squelched peers and switch the slot to
     * Counting state. The idle peers are collected first and
     * handled after the iteration over the peers, so a handler
     * that removes peers from the slot runs against a settled map.
     * @param validator Public key of the source validator
     */
    void
    deleteIdlePeer(PublicKey const& validator);

    /**
     * Get random squelch duration between kMinUnsquelchExpire and
     * min(max(kMaxUnsquelchExpireDefault, kSquelchPerPeer * npeers),
     *     kMaxUnsquelchExpirePeers)
     * @param npeers number of peers that can be squelched in the Slot
     */
    std::chrono::seconds
    getSquelchDuration(std::size_t npeers);

private:
    /**
     * Reset counts of peers in Selected or Counting state
     */
    void
    resetCounts();

    /**
     * Initialize slot to Counting state
     */
    void
    initCounting();

    /**
     * Data maintained for each peer
     */
    struct PeerInfo
    {
        PeerState state;         // peer's state
        std::size_t count;       // message count
        time_point expire;       // squelch expiration time
        time_point lastMessage;  // time last message received
    };

    std::unordered_map<ID, PeerInfo> peers_;  // peer's data

    // pool of peers considered as the source of messages
    // from validator - peers that reached kMinMessageThreshold
    std::unordered_set<ID> considered_;

    // number of peers that reached kMaxMessageThreshold
    std::uint16_t reachedThreshold_{0};

    // last time peers were selected, used to age the slot
    ClockType::time_point lastSelected_;

    SlotState state_{SlotState::Counting};  // slot's state
    SquelchHandler const& handler_;         // squelch/unsquelch handler
    beast::Journal const journal_;          // logging

    // the maximum number of peers that should be selected as a validator
    // message source
    uint16_t const maxSelectedPeers_;
};

template <typename ClockType>
void
Slot<ClockType>::deleteIdlePeer(PublicKey const& validator)
{
    using namespace std::chrono;
    auto const now = ClockType::now();
    // Collected first: deletePeer() may call the unsquelch handler, which may
    // remove peers from peers_. That must not happen during the iteration.
    std::vector<ID> idle;
    for (auto const& [id, peer] : peers_)
    {
        if (now - peer.lastMessage > kIdled)
        {
            JLOG(journal_.trace())
                << "deleteIdlePeer: " << Slice(validator) << " " << id << " idled "
                << duration_cast<seconds>(now - peer.lastMessage).count() << " selected "
                << (peer.state == PeerState::Selected);
            idle.push_back(id);
        }
    }
    for (auto const id : idle)
        deletePeer(validator, id, false);
}

template <typename ClockType>
void
Slot<ClockType>::update(
    PublicKey const& validator,
    ID id,
    protocol::MessageType type,
    IgnoredSquelchCallback callback)
{
    using namespace std::chrono;
    auto const now = ClockType::now();
    auto const it = peers_.find(id);
    // First message from this peer
    if (it == peers_.end())
    {
        JLOG(journal_.trace()) << "update: adding peer " << Slice(validator) << " " << id;
        peers_.emplace(std::make_pair(id, PeerInfo{PeerState::Counting, 0, now, now}));
        initCounting();
        return;
    }
    // Message from a peer with expired squelch
    if (it->second.state == PeerState::Squelched && now > it->second.expire)
    {
        JLOG(journal_.trace()) << "update: squelch expired " << Slice(validator) << " " << id;
        it->second.state = PeerState::Counting;
        it->second.lastMessage = now;
        initCounting();
        return;
    }

    auto& peer = it->second;

    JLOG(journal_.trace()) << "update: existing peer " << Slice(validator) << " " << id
                           << " slot state " << static_cast<int>(state_) << " peer state "
                           << static_cast<int>(peer.state) << " count " << peer.count << " last "
                           << duration_cast<milliseconds>(now - peer.lastMessage).count()
                           << " pool " << considered_.size() << " threshold " << reachedThreshold_
                           << " " << (type == protocol::mtVALIDATION ? "validation" : "proposal");

    peer.lastMessage = now;

    // report if we received a message from a squelched peer
    if (peer.state == PeerState::Squelched)
        callback();

    if (state_ != SlotState::Counting || peer.state == PeerState::Squelched)
        return;

    if (++peer.count > kMinMessageThreshold)
        considered_.insert(id);
    if (peer.count == (kMaxMessageThreshold + 1))
        ++reachedThreshold_;

    if (now - lastSelected_ > 2 * kMaxUnsquelchExpireDefault)
    {
        JLOG(journal_.trace()) << "update: resetting due to inactivity " << Slice(validator) << " "
                               << id << " " << duration_cast<seconds>(now - lastSelected_).count();
        initCounting();
        return;
    }

    if (reachedThreshold_ == maxSelectedPeers_)
    {
        // Randomly select maxSelectedPeers_ peers from considered.
        // Exclude peers that have been idling > IDLED -
        // it's possible that deleteIdlePeer() has not been called yet.
        // If number of remaining peers != maxSelectedPeers_
        // then reset the Counting state and let deleteIdlePeer() handle
        // idled peers.
        std::unordered_set<ID> selected;
        auto const consideredPoolSize = considered_.size();
        while (selected.size() != maxSelectedPeers_ && !considered_.empty())
        {
            auto const i = considered_.size() == 1 ? 0 : randInt(considered_.size() - 1);
            auto const it = std::next(considered_.begin(), i);
            auto const id = *it;
            considered_.erase(it);
            auto const& itPeers = peers_.find(id);
            if (itPeers == peers_.end())
            {
                JLOG(journal_.error())
                    << "update: peer not found " << Slice(validator) << " " << id;
                continue;
            }
            if (now - itPeers->second.lastMessage < kIdled)
                selected.insert(id);
        }

        if (selected.size() != maxSelectedPeers_)
        {
            JLOG(journal_.trace()) << "update: selection failed " << Slice(validator) << " " << id;
            initCounting();
            return;
        }

        lastSelected_ = now;

        auto const s = selected.begin();
        JLOG(journal_.trace()) << "update: " << Slice(validator) << " " << id << " pool size "
                               << consideredPoolSize << " selected " << *s << " "
                               << *std::next(s, 1) << " " << *std::next(s, 2);

        XRPL_ASSERT(
            peers_.size() >= maxSelectedPeers_, "xrpl::reduce_relay::Slot::update : minimum peers");

        // squelch peers which are not selected and
        // not already squelched
        std::stringstream str;
        // Squelched after the loop: the handler may remove peers from peers_.
        // That must not happen during the iteration.
        std::vector<std::pair<ID, std::chrono::seconds>> toSquelch;
        for (auto& [k, v] : peers_)
        {
            v.count = 0;

            if (selected.find(k) != selected.end())
            {
                v.state = PeerState::Selected;
            }
            else if (v.state != PeerState::Squelched)
            {
                if (journal_.trace())
                    str << k << " ";
                v.state = PeerState::Squelched;
                std::chrono::seconds const duration =
                    getSquelchDuration(peers_.size() - maxSelectedPeers_);
                v.expire = now + duration;
                toSquelch.emplace_back(k, duration);
            }
        }
        JLOG(journal_.trace()) << "update: squelching " << Slice(validator) << " " << id << " "
                               << str.str();
        considered_.clear();
        reachedThreshold_ = 0;
        state_ = SlotState::Selected;
        for (auto const& [k, duration] : toSquelch)
        {
            // A handler may have reset the slot or removed the peer.
            if (state_ != SlotState::Selected)
                break;
            if (auto const it = peers_.find(k);
                it == peers_.end() || it->second.state != PeerState::Squelched)
                continue;
            handler_.squelch(validator, k, duration);
        }
    }
}

template <typename ClockType>
std::chrono::seconds
Slot<ClockType>::getSquelchDuration(std::size_t npeers)
{
    using namespace std::chrono;
    auto m = std::max(kMaxUnsquelchExpireDefault, seconds{kSquelchPerPeer * npeers});
    if (m > kMaxUnsquelchExpirePeers)
    {
        m = kMaxUnsquelchExpirePeers;
        JLOG(journal_.warn()) << "getSquelchDuration: unexpected squelch duration " << npeers;
    }
    return seconds{xrpl::randInt(kMinUnsquelchExpire / 1s, m / 1s)};
}

template <typename ClockType>
void
Slot<ClockType>::deletePeer(PublicKey const& validator, ID id, bool erase)
{
    auto const it = peers_.find(id);
    if (it != peers_.end())
    {
        std::vector<Peer::ID> toUnsquelch;

        JLOG(journal_.trace()) << "deletePeer: " << Slice(validator) << " " << id << " selected "
                               << (it->second.state == PeerState::Selected) << " considered "
                               << considered_.contains(id) << " erase " << erase;
        auto const now = ClockType::now();
        if (it->second.state == PeerState::Selected)
        {
            for (auto& [k, v] : peers_)
            {
                if (v.state == PeerState::Squelched)
                    toUnsquelch.push_back(k);
                v.state = PeerState::Counting;
                v.count = 0;
                v.expire = now;
            }

            considered_.clear();
            reachedThreshold_ = 0;
            state_ = SlotState::Counting;
        }
        else if (considered_.contains(id))
        {
            if (it->second.count > kMaxMessageThreshold)
                --reachedThreshold_;
            considered_.erase(id);
        }

        it->second.lastMessage = now;
        it->second.count = 0;

        if (erase)
            peers_.erase(it);

        // Must be after peers_.erase(it)
        for (auto const& k : toUnsquelch)
            handler_.unsquelch(validator, k);
    }
}

template <typename ClockType>
void
Slot<ClockType>::resetCounts()
{
    for (auto& [_, peer] : peers_)
    {
        (void)_;
        peer.count = 0;
    }
}

template <typename ClockType>
void
Slot<ClockType>::initCounting()
{
    state_ = SlotState::Counting;
    considered_.clear();
    reachedThreshold_ = 0;
    resetCounts();
}

template <typename ClockType>
std::uint16_t
Slot<ClockType>::inState(PeerState state) const
{
    return std::count_if(
        peers_.begin(), peers_.end(), [&](auto const& it) { return (it.second.state == state); });
}

template <typename ClockType>
std::uint16_t
Slot<ClockType>::notInState(PeerState state) const
{
    return std::count_if(
        peers_.begin(), peers_.end(), [&](auto const& it) { return (it.second.state != state); });
}

template <typename ClockType>
std::set<Peer::ID>
Slot<ClockType>::getSelected() const
{
    std::set<ID> r;
    for (auto const& [id, info] : peers_)
    {
        if (info.state == PeerState::Selected)
            r.insert(id);
    }
    return r;
}

template <typename ClockType>
std::unordered_map<Peer::ID, std::tuple<PeerState, uint16_t, uint32_t, uint32_t>>
Slot<ClockType>::getPeers() const
{
    using namespace std::chrono;
    auto r = std::
        unordered_map<ID, std::tuple<PeerState, std::uint16_t, std::uint32_t, std::uint32_t>>();

    for (auto const& [id, info] : peers_)
    {
        r.emplace(
            std::make_pair(
                id,
                std::move(
                    std::make_tuple(
                        info.state,
                        info.count,
                        epoch<milliseconds>(info.expire).count(),
                        epoch<milliseconds>(info.lastMessage).count()))));
    }

    return r;
}

/**
 * Slots is a container for validator's Slot and handles Slot update
 * when a message is received from a validator. It also handles Slot aging
 * and checks for peers which are disconnected or stopped relaying the messages.
 */
template <typename ClockType>
class Slots final
{
    using time_point = ClockType::time_point;
    using ID = Peer::ID;

    /**
     * A recently received message. Every lookup first erases the records that
     * are kIdled old or older.
     *
     * @code
     *   peersWithMessage: message hash ──> MessageRecord
     *                                        ├── validator (signed it)
     *                                        └── peers     (sent it to us)
     * @endcode
     *
     * @code
     * // The relay records the signer before any copy can reach the slots.
     * slots.recordSigner(key, validator);                     // {validator, {}}
     * slots.updateSlotAndSquelch(key, peer, type, callback);  // {validator, {peer}}
     * // The same copy from the same peer again is not counted.
     * slots.updateSlotAndSquelch(key, peer, type, callback);
     * @endcode
     *
     * @note Not thread-safe, like the rest of Slots. OverlayImpl reaches the
     *     records only from its strand.
     */
    struct MessageRecord
    {
        PublicKey validator;           ///< Public key of the validator that signed the message
        std::unordered_set<ID> peers;  ///< Peers the message was received from
    };

    using Messages =
        beast::AgedUnorderedMap<UInt256, MessageRecord, ClockType, HardenedHash<StrongHash>>;

public:
    /**
     * @param registry The service registry.
     * @param handler Squelch/unsquelch implementation
     * @param config reference to the global config
     */
    Slots(ServiceRegistry& registry, SquelchHandler const& handler, Config const& config)
        : handler_(handler)
        , logs_(registry.getLogs())
        , journal_(registry.getJournal("Slots"))
        , baseSquelchEnabled_(config.vpReduceRelayBaseSquelchEnable)
        , maxSelectedPeers_(config.vpReduceRelaySquelchMaxSelectedPeers)
    {
    }
    ~Slots() = default;

    /**
     * Check if base squelching feature is enabled and ready
     */
    bool
    baseSquelchReady()
    {
        return baseSquelchEnabled_ && reduceRelayReady();
    }

    /**
     * Check if reduce_relay::kWaitOnBootup time passed since startup
     */
    bool
    reduceRelayReady()
    {
        if (!reduceRelayReady_)
        {
            reduceRelayReady_ = reduce_relay::epoch<std::chrono::minutes>(ClockType::now()) >
                reduce_relay::kWaitOnBootup;
        }

        return reduceRelayReady_;
    }

    /**
     * Calls Slot::update of Slot associated with the validator, with a noop
     * callback.
     * @param key Message's hash
     * @param validator Validator's public key
     * @param id Peer's id which received the message
     * @param type Received protocol message type
     */
    void
    updateSlotAndSquelch(
        UInt256 const& key,
        PublicKey const& validator,
        ID id,
        protocol::MessageType type)
    {
        updateSlotAndSquelch(key, validator, id, type, [] {});
    }

    /**
     * Calls Slot::update of Slot associated with the validator.
     * @param key Message's hash
     * @param validator Validator's public key
     * @param id Peer's id which received the message
     * @param type Received protocol message type
     * @param callback A callback to report ignored validations
     */
    void
    updateSlotAndSquelch(
        UInt256 const& key,
        PublicKey const& validator,
        ID id,
        protocol::MessageType type,
        Slot<ClockType>::IgnoredSquelchCallback callback);

    /**
     * Records the validator that signed a message.
     *
     * A later copy of the message can then update the validator's slot by the
     * message's hash alone. A message that already has a record keeps it. A
     * record ages out kIdled after it is made. A zero hash is not recorded,
     * like in addPeerMessage.
     *
     * @param key Message's hash
     * @param validator Public key of the validator that signed the message
     */
    void
    recordSigner(UInt256 const& key, PublicKey const& validator);

    /**
     * Calls Slot::update of the Slot of the validator recorded as the
     * message's signer.
     *
     * Does nothing when the message has no record. That is the case once its
     * record ages out. Records age on ClockType, which for UptimeClock ticks
     * in whole seconds. So a record can age out up to a second before
     * PeerImp's kIdled window closes, and a copy in that last second is not
     * counted.
     *
     * @param key Message's hash
     * @param id Id of the peer the message came from
     * @param type Received protocol message type
     * @param callback Called when the message came from a squelched peer
     */
    void
    updateSlotAndSquelch(
        UInt256 const& key,
        ID id,
        protocol::MessageType type,
        Slot<ClockType>::IgnoredSquelchCallback callback);

    /**
     * Check if peers stopped relaying messages
     * and if slots stopped receiving messages from the validator.
     */
    void
    deleteIdlePeers();

    /**
     * Return number of peers in state
     */
    [[nodiscard]] std::optional<std::uint16_t>
    inState(PublicKey const& validator, PeerState state) const
    {
        auto const& it = slots_.find(validator);
        if (it != slots_.end())
            return it->second.inState(state);
        return {};
    }

    /**
     * Return number of peers not in state
     */
    [[nodiscard]] std::optional<std::uint16_t>
    notInState(PublicKey const& validator, PeerState state) const
    {
        auto const& it = slots_.find(validator);
        if (it != slots_.end())
            return it->second.notInState(state);
        return {};
    }

    /**
     * Return true if Slot is in state
     */
    [[nodiscard]] bool
    inState(PublicKey const& validator, SlotState state) const
    {
        auto const& it = slots_.find(validator);
        if (it != slots_.end())
            return it->second.state_ == state;
        return false;
    }

    /**
     * Get selected peers
     */
    std::set<ID>
    getSelected(PublicKey const& validator)
    {
        auto const& it = slots_.find(validator);
        if (it != slots_.end())
            return it->second.getSelected();
        return {};
    }

    /**
     * Get peers info. Return map of peer's state, count, and squelch
     * expiration milliseconds.
     */
    std::unordered_map<Peer::ID, std::tuple<PeerState, uint16_t, uint32_t, std::uint32_t>>
    getPeers(PublicKey const& validator)
    {
        auto const& it = slots_.find(validator);
        if (it != slots_.end())
            return it->second.getPeers();
        return {};
    }

    /**
     * Get Slot's state
     */
    std::optional<SlotState>
    getState(PublicKey const& validator)
    {
        auto const& it = slots_.find(validator);
        if (it != slots_.end())
            return it->second.getState();
        return {};
    }

    /**
     * Called when a peer is deleted. If the peer was selected to be the
     * source of messages from the validator then squelched peers have to be
     * unsquelched.
     * @param id Peer's id
     * @param erase If true then erase the peer
     */
    void
    deletePeer(ID id, bool erase);

private:
    /**
     * Adds the peer to the message's record, unless the message already came
     * from that peer. A new record names the validator as the signer. It
     * records nothing for a zero key.
     *
     * @param key Message's hash
     * @param validator Public key of the validator that signed the message
     * @param id Id of the peer the message came from
     * @return false if the peer is already in the message's record. True
     *     otherwise. A zero key always gets true.
     */
    bool
    addPeerMessage(UInt256 const& key, PublicKey const& validator, ID id);

    /**
     * Fails an assertion if a Slots entry point is entered while another one
     * is still running. Slots is not re-entrant: the squelch handler is called
     * from inside loops over slots_ and over a Slot's peers_, so a handler
     * that calls back into Slots would modify a container while it is being
     * iterated. The guard turns that into an assertion rather than undefined
     * behaviour. Slots runs on one strand, so a plain bool is enough.
     */
    class ReentrancyGuard final
    {
    public:
        explicit ReentrancyGuard(bool& active) : active_(active)
        {
            XRPL_ASSERT(
                !active_.get(),
                "xrpl::reduce_relay::Slots::ReentrancyGuard : Slots is not re-entered");
            active_.get() = true;
        }

        ~ReentrancyGuard()
        {
            active_.get() = false;
        }

        ReentrancyGuard(ReentrancyGuard const&) = delete;
        ReentrancyGuard&
        operator=(ReentrancyGuard const&) = delete;

    private:
        std::reference_wrapper<bool> active_;
    };

    std::atomic_bool reduceRelayReady_{false};
    bool active_{false};

    HashMap<PublicKey, Slot<ClockType>> slots_;
    SquelchHandler const& handler_;  // squelch/unsquelch handler
    Logs& logs_;
    beast::Journal const journal_;

    bool const baseSquelchEnabled_;
    uint16_t const maxSelectedPeers_;

    /**
     * Records of recently received messages, keyed by hash. Every lookup first
     * erases the records that are kIdled old or older. The records count each
     * message once per peer. They also give the signer of a copy known only by
     * its hash. PeerImp passes on no copy that arrives kIdled or more after the
     * message was relayed. PeerImp times that window with its stopwatch, but
     * the records age on ClockType. With UptimeClock, which ticks in whole
     * seconds, a record can be erased up to a second early. Shared by every
     * Slots with the same clock type.
     */
    inline static Messages peersWithMessage{beast::getAbstractClock<ClockType>()};
};

template <typename ClockType>
bool
Slots<ClockType>::addPeerMessage(UInt256 const& key, PublicKey const& validator, ID id)
{
    beast::expire(peersWithMessage, reduce_relay::kIdled);

    if (key.isNonZero())
    {
        auto const it = peersWithMessage.find(key);

        if (it == peersWithMessage.end())
        {
            JLOG(journal_.trace()) << "addPeerMessage: new " << to_string(key) << " " << id;
            peersWithMessage.emplace(key, MessageRecord{.validator = validator, .peers = {id}});
            return true;
        }

        if (it->second.peers.contains(id))
        {
            JLOG(journal_.trace())
                << "addPeerMessage: duplicate message " << to_string(key) << " " << id;
            return false;
        }

        JLOG(journal_.trace()) << "addPeerMessage: added " << to_string(key) << " " << id;

        it->second.peers.insert(id);
    }

    return true;
}

template <typename ClockType>
void
Slots<ClockType>::recordSigner(UInt256 const& key, PublicKey const& validator)
{
    ReentrancyGuard const guard{active_};

    beast::expire(peersWithMessage, reduce_relay::kIdled);

    if (key.isNonZero())
        peersWithMessage.emplace(key, MessageRecord{.validator = validator, .peers = {}});
}

template <typename ClockType>
void
Slots<ClockType>::updateSlotAndSquelch(
    UInt256 const& key,
    ID id,
    protocol::MessageType type,
    Slot<ClockType>::IgnoredSquelchCallback callback)
{
    beast::expire(peersWithMessage, reduce_relay::kIdled);

    auto const record = peersWithMessage.find(key);

    if (record == peersWithMessage.end())
        return;

    // Copied, because the update below expires records. That can erase this
    // one.
    auto const validator = record->second.validator;
    updateSlotAndSquelch(key, validator, id, type, std::move(callback));
}

template <typename ClockType>
void
Slots<ClockType>::updateSlotAndSquelch(
    UInt256 const& key,
    PublicKey const& validator,
    ID id,
    protocol::MessageType type,
    Slot<ClockType>::IgnoredSquelchCallback callback)
{
    ReentrancyGuard const guard{active_};

    if (!addPeerMessage(key, validator, id))
        return;

    auto const it = slots_.find(validator);
    if (it == slots_.end())
    {
        JLOG(journal_.trace()) << "updateSlotAndSquelch: new slot " << Slice(validator);
        auto const it =
            slots_
                .emplace(
                    std::make_pair(
                        validator,
                        Slot<ClockType>(handler_, logs_.journal("Slot"), maxSelectedPeers_)))
                .first;
        it->second.update(validator, id, type, callback);
    }
    else
    {
        it->second.update(validator, id, type, callback);
    }
}

template <typename ClockType>
void
Slots<ClockType>::deletePeer(ID id, bool erase)
{
    ReentrancyGuard const guard{active_};

    for (auto& [validator, slot] : slots_)
        slot.deletePeer(validator, id, erase);
}

template <typename ClockType>
void
Slots<ClockType>::deleteIdlePeers()
{
    ReentrancyGuard const guard{active_};

    auto const now = ClockType::now();

    for (auto it = slots_.begin(); it != slots_.end();)
    {
        it->second.deleteIdlePeer(it->first);
        if (now - it->second.getLastSelected() > kMaxUnsquelchExpireDefault)
        {
            JLOG(journal_.trace()) << "deleteIdlePeers: deleting idle slot " << Slice(it->first);
            it = slots_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

}  // namespace xrpl::reduce_relay
