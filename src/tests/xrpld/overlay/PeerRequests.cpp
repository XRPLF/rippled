#include <xrpld/overlay/PeerRequests.h>

#include <xrpl/basics/chrono.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <vector>

namespace xrpl {

namespace {

using Requests = PeerRequests<std::uint32_t>;
using Answer = Requests::Answer;

constexpr auto kTimeout{Requests::kTimeout};
constexpr std::chrono::seconds kSecond{1};

/**
 * Fixture with a request table on a manual clock.
 */
struct PeerRequestsTest : public ::testing::Test
{
    TestStopwatch clock;
    Requests requests{clock};
};

}  // namespace

TEST_F(PeerRequestsTest, a_request_is_awaited_until_the_timeout_and_taken_once)
{
    requests.add(1);
    clock.advance(kTimeout);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, a_request_past_its_timeout_is_late_for_one_more_timeout)
{
    requests.add(1);
    requests.add(2);
    clock.advance(kTimeout + kSecond);
    EXPECT_EQ(requests.take(1), Answer::Late);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);

    // Now exactly one timeout past expiry, the last instant the request is still kept.
    clock.advance(kTimeout - kSecond);
    EXPECT_EQ(requests.take(2), Answer::Late);
}

TEST_F(PeerRequestsTest, a_request_is_forgotten_after_two_timeouts)
{
    requests.add(1);
    clock.advance((2 * kTimeout) + kSecond);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, a_request_given_a_timeout_is_awaited_until_it)
{
    constexpr auto kLonger{kTimeout * 2};
    requests.add(1, kLonger);
    requests.add(2);
    clock.advance(kLonger);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(2), Answer::Late);

    // Late for one more of its own timeout, then forgotten.
    requests.add(1, kLonger);
    clock.advance((2 * kLonger) + kSecond);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, requests_added_together_can_each_have_their_own_timeout)
{
    constexpr auto kLonger{kTimeout * 2};
    std::vector<std::uint32_t> const asked{1, 2};
    requests.add(asked, [&](std::uint32_t key) { return key == 1 ? kLonger : kTimeout; });

    clock.advance(kTimeout + kSecond);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(2), Answer::Late);
}

TEST_F(PeerRequestsTest, a_key_never_asked_for_is_unrequested)
{
    requests.add(1);
    EXPECT_EQ(requests.take(2), Answer::Unrequested);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
}

TEST_F(PeerRequestsTest, asking_again_allows_another_reply_and_restarts_the_wait)
{
    requests.add(1);
    clock.advance(kTimeout);
    requests.add(1);
    clock.advance(kTimeout);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, asking_again_while_late_makes_the_earlier_request_awaited)
{
    requests.add(1);
    clock.advance(kTimeout + kSecond);
    requests.add(1);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, add_up_to_allows_at_most_that_many_replies)
{
    requests.addUpTo(1, 2);
    requests.addUpTo(1, 2);
    requests.addUpTo(1, 2);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, add_up_to_at_the_limit_still_restarts_the_wait)
{
    requests.addUpTo(1, 1);
    clock.advance(kTimeout);
    requests.addUpTo(1, 1);
    clock.advance(kTimeout);
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, pending_replies_count_each_request_until_taken_or_forgotten)
{
    EXPECT_EQ(requests.pendingReplies(), 0u);
    requests.add(1);
    requests.add(1);
    requests.add(2);
    EXPECT_EQ(requests.pendingReplies(), 3u);

    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.pendingReplies(), 2u);

    // Late requests still count, forgotten ones do not, though nothing has dropped them yet.
    clock.advance(kTimeout + kSecond);
    EXPECT_EQ(requests.pendingReplies(), 2u);
    clock.advance(kTimeout);
    EXPECT_EQ(requests.pendingReplies(), 0u);
}

TEST_F(PeerRequestsTest, pending_replies_can_count_only_the_requests_a_predicate_selects)
{
    requests.add(1);
    requests.add(1);
    requests.add(2);
    requests.add(3);
    auto const odd = [](std::uint32_t const key) { return key % 2 == 1; };
    EXPECT_EQ(requests.pendingReplies(odd), 3u);

    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.pendingReplies(odd), 2u);

    // Forgotten requests do not count, as with no predicate.
    clock.advance(kTimeout + kTimeout + kSecond);
    EXPECT_EQ(requests.pendingReplies(odd), 0u);
}

TEST_F(PeerRequestsTest, take_each_consumes_one_request_for_each_awaited_key)
{
    std::vector<std::uint32_t> const asked{1, 2, 3};
    requests.add(asked);
    requests.add(1);

    // A key listed twice consumes one request, so its second copy is unrequested, as is a key
    // never asked for.
    std::vector<std::uint32_t> const reply{1, 1, 2, 4};
    EXPECT_EQ(
        requests.takeEach(reply),
        (std::vector<Answer>{
            Answer::Awaited, Answer::Unrequested, Answer::Awaited, Answer::Unrequested}));

    // The second request for 1, and the one for 3, are still awaited.
    EXPECT_EQ(requests.take(1), Answer::Awaited);
    EXPECT_EQ(requests.take(2), Answer::Unrequested);
    EXPECT_EQ(requests.take(3), Answer::Awaited);
}

TEST_F(PeerRequestsTest, take_each_reports_a_late_request)
{
    requests.add(1);
    clock.advance(kTimeout + kSecond);
    requests.add(2);

    std::vector<std::uint32_t> const reply{1, 2};
    EXPECT_EQ(requests.takeEach(reply), (std::vector<Answer>{Answer::Late, Answer::Awaited}));
    EXPECT_EQ(requests.take(1), Answer::Unrequested);
}

TEST_F(PeerRequestsTest, take_each_consumes_one_request_for_a_late_key_listed_twice)
{
    requests.add(1);
    requests.add(1);
    clock.advance(kTimeout + kSecond);

    std::vector<std::uint32_t> const reply{1, 1};
    EXPECT_EQ(requests.takeEach(reply), (std::vector<Answer>{Answer::Late, Answer::Unrequested}));
    EXPECT_EQ(requests.take(1), Answer::Late);
}

TEST_F(PeerRequestsTest, take_each_with_nothing_asked_finds_each_key_unrequested)
{
    std::vector<std::uint32_t> const reply{1, 2};
    EXPECT_EQ(
        requests.takeEach(reply), (std::vector<Answer>{Answer::Unrequested, Answer::Unrequested}));
}

}  // namespace xrpl
