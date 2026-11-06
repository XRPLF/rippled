#pragma once

#include <xrpl/basics/Mutex.hpp>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/chrono.h>

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <type_traits>
#include <vector>

namespace xrpl {

/**
 * Requests sent to one peer whose replies are still awaited.
 *
 * Each request asks the peer for something identified by a `Key`, and a reply
 * holding that thing consumes one request. So asking twice for the same thing
 * allows two replies. Requests for the same thing expire together, a timeout
 * after the latest was sent, since replies to the earlier ones arrive first.
 * An expired request is kept for one more timeout, so a reply that arrives in
 * that time is known to be late rather than unrequested.
 *
 * Safe to use from any thread. Each call costs time linear in the requests
 * kept.
 *
 * @tparam Key What a request asks for. Must be hashable by HardenedHash.
 */
template <class Key>
class PeerRequests
{
public:
    /**
     * How long a request is awaited, unless it is given another timeout.
     */
    static constexpr std::chrono::seconds kTimeout{30};

    /**
     * What a reply holding a key answers.
     */
    enum class Answer : std::uint8_t {
        Awaited,      ///< A request whose reply is awaited.
        Late,         ///< A request whose timeout ran out within the last timeout.
        Unrequested,  ///< No request kept for it.
    };

    /**
     * @param clock The clock requests are timed with.
     */
    explicit PeerRequests(Stopwatch& clock) : clock_(clock)
    {
    }

    /**
     * Records that the peer was asked for each of `keys`. Asking again for
     * something still kept allows one more reply and restarts the wait.
     *
     * @param keys What was asked for.
     * @param timeoutFor How long the reply holding a key is awaited, given the
     *        key.
     */
    template <class TimeoutFor>
        requires std::is_invocable_r_v<std::chrono::seconds, TimeoutFor const&, Key const&>
    void
    add(std::span<Key const> keys, TimeoutFor const& timeoutFor)
    {
        auto requests{requests_.lock()};
        auto const now{clock_.now()};
        dropForgotten(*requests, now);

        for (auto const& key : keys)
            record(*requests, key, now, timeoutFor(key));
    }

    /**
     * Records that the peer was asked for each of `keys`, all awaited as long.
     *
     * @param keys What was asked for.
     * @param timeout How long the replies are awaited.
     */
    void
    add(std::span<Key const> keys, std::chrono::seconds timeout = kTimeout)
    {
        add(keys, [timeout](Key const&) { return timeout; });
    }

    /**
     * Records that the peer was asked for `key`.
     *
     * @param key What was asked for.
     * @param timeout How long the reply is awaited.
     */
    void
    add(Key const& key, std::chrono::seconds timeout = kTimeout)
    {
        add(std::span<Key const>{&key, 1}, timeout);
    }

    /**
     * @return How many replies are still allowed, counting those to requests
     *         whose timeout ran out.
     */
    [[nodiscard]] std::size_t
    pendingReplies() const
    {
        return pendingReplies([](Key const&) { return true; });
    }

    /**
     * @param matches Which requests to count, called with each request's key.
     * @return How many replies are still allowed to the requests `matches`
     *         selects, counting those whose timeout ran out.
     */
    template <class Predicate>
    [[nodiscard]] std::size_t
    pendingReplies(Predicate const& matches) const
    {
        auto const requests{requests_.lock()};
        auto const now{clock_.now()};
        auto pending = std::size_t{};
        for (auto const& [key, replies] : *requests)
        {
            if (now <= replies.forgotten && matches(key))
                pending += replies.count;
        }
        return pending;
    }

    /**
     * Consumes one request for each of `keys` that the peer was asked for. A
     * key listed more than once consumes one request, so its later copies are
     * unrequested.
     *
     * @param keys What the reply holds.
     * @return What each of `keys` answers, in the same order.
     */
    template <std::ranges::input_range Keys>
        requires std::convertible_to<std::ranges::range_reference_t<Keys>, Key>
    std::vector<Answer>
    takeEach(Keys&& keys)
    {
        auto requests{requests_.lock()};
        auto const now{clock_.now()};
        dropForgotten(*requests, now);

        auto answers = std::vector<Answer>{};
        auto taken = std::vector<Key>{};
        for (Key const& key : keys)
        {
            auto const replies{requests->find(key)};
            if (replies == requests->end() || std::ranges::contains(taken, key))
            {
                answers.push_back(Answer::Unrequested);
                continue;
            }

            taken.push_back(key);
            answers.push_back(now > replies->second.expires ? Answer::Late : Answer::Awaited);
            if (--replies->second.count == 0)
                requests->erase(replies);
        }
        return answers;
    }

    /**
     * Consumes one request for `key`, if the peer was asked for it.
     *
     * @param key What the reply holds.
     * @return What the reply answers.
     */
    Answer
    take(Key const& key)
    {
        return takeEach(std::span<Key const>{&key, 1}).front();
    }

private:
    /**
     * Requests for one thing whose replies have not arrived.
     */
    struct Kept
    {
        /**
         * Replies still allowed, one for each request.
         */
        std::uint32_t count{};

        /**
         * When the latest request's timeout runs out.
         */
        Stopwatch::time_point expires;

        /**
         * When the requests stop being kept, one timeout after they expire.
         */
        Stopwatch::time_point forgotten;
    };

    using Map = HardenedHashMap<Key, Kept>;

    /**
     * Records one more request for `key`.
     *
     * @param requests The requests.
     * @param key What was asked for.
     * @param now The time now.
     * @param timeout How long the reply is awaited.
     */
    static void
    record(Map& requests, Key const& key, Stopwatch::time_point now, std::chrono::seconds timeout)
    {
        auto& replies{requests[key]};
        ++replies.count;
        replies.expires = now + timeout;
        replies.forgotten = replies.expires + timeout;
    }

    /**
     * Drops the requests no longer kept.
     *
     * @param requests The requests.
     * @param now The time now.
     */
    static void
    dropForgotten(Map& requests, Stopwatch::time_point now)
    {
        std::erase_if(
            requests, [&now](auto const& request) { return now > request.second.forgotten; });
    }

    Stopwatch& clock_;
    Mutex<Map> requests_;
};

}  // namespace xrpl
