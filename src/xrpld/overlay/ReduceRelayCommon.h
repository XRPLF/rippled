#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>

// Blog post explaining the rationale behind reduction of flooding gossip
// protocol:
// https://xrpl.org/blog/2021/message-routing-optimizations-pt-1-proposal-validation-relaying.html

namespace xrpl::reduce_relay {

// Peer's squelch is limited in time to
// rand{MIN_UNSQUELCH_EXPIRE, max_squelch},
// where max_squelch is
// min(max(MAX_UNSQUELCH_EXPIRE_DEFAULT, SQUELCH_PER_PEER * number_of_peers),
//     MAX_UNSQUELCH_EXPIRE_PEERS)
static constexpr auto kMinUnsquelchExpire = std::chrono::seconds{300};
static constexpr auto kMaxUnsquelchExpireDefault = std::chrono::seconds{600};
static constexpr auto kSquelchPerPeer = std::chrono::seconds(10);
static constexpr auto kMaxUnsquelchExpirePeers = std::chrono::seconds{3600};
// Maximum number of validators a node keeps squelched for one peer. Squelches beyond this are
// rejected, which bounds the state kept per peer. Peers are not expected to reach it: a rejected
// squelch just means the peer keeps relaying that validator to us. It only needs to exceed the
// number of validators active on the network. Raise it if the validator count grows.
static constexpr std::size_t kMaxSquelchedValidators = 1000;
// No message received threshold before identifying a peer as idled
static constexpr auto kIdled = std::chrono::seconds{8};
// Message count threshold to start selecting peers as the source
// of messages from the validator. We add peers who reach
// kMinMessageThreshold to considered pool once kMaxSelectedPeers
// reach kMaxMessageThreshold.
static constexpr uint16_t kMinMessageThreshold = 19;
static constexpr uint16_t kMaxMessageThreshold = 20;
// Max selected peers to choose as the source of messages from validator
static constexpr uint16_t kMaxSelectedPeers = 5;
// Wait before reduce-relay feature is enabled on boot up to let
// the server establish peer connections
static constexpr auto kWaitOnBootup = std::chrono::minutes{10};
// Maximum size of the aggregated transaction hashes per peer.
// Once we get to high tps throughput, this cap will prevent
// TMTransactions from exceeding the current protocol message
// size limit of 64MB.
static constexpr std::size_t kMaxTxQueueSize = 10000;

}  // namespace xrpl::reduce_relay
