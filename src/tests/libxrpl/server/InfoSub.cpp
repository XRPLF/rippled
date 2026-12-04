#include <xrpl/server/InfoSub.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>

using namespace xrpl;

namespace {

/**
 * An `InfoSub::Source` whose every method is a no-op returning a default, for
 * an `InfoSub` that a test sends to directly.
 */
class NullSource : public InfoSub::Source
{
public:
    void
    subAccount(InfoSub::Ref, HashSet<AccountID> const&, bool) override
    {
    }

    void
    unsubAccount(InfoSub::Ref, HashSet<AccountID> const&, bool) override
    {
    }

    void
    unsubAccountInternal(std::uint64_t, HashSet<AccountID> const&, bool) override
    {
    }

    ErrorCodeI
    subAccountHistory(InfoSub::Ref, AccountID const&) override
    {
        return {};
    }

    void
    unsubAccountHistory(InfoSub::Ref, AccountID const&, bool) override
    {
    }

    void
    unsubAccountHistoryInternal(std::uint64_t, AccountID const&, bool) override
    {
    }

    void
    unsubMPTInternal(std::uint64_t, MPTID const&) override
    {
    }

    void
    scheduleAccountCleanup(
        std::uint64_t,
        HashSet<AccountID>,
        HashSet<AccountID>,
        HashSet<AccountID>) override
    {
    }

    bool
    subLedger(InfoSub::Ref, json::Value&) override
    {
        return {};
    }

    bool
    unsubLedger(std::uint64_t) override
    {
        return {};
    }

    bool
    subBookChanges(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubBookChanges(std::uint64_t) override
    {
        return {};
    }

    bool
    subManifests(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubManifests(std::uint64_t) override
    {
        return {};
    }

    void
    pubManifest(Manifest const&) override
    {
    }

    bool
    subServer(InfoSub::Ref, json::Value&, bool) override
    {
        return {};
    }

    bool
    unsubServer(std::uint64_t) override
    {
        return {};
    }

    bool
    subBook(InfoSub::Ref, Book const&) override
    {
        return {};
    }

    bool
    unsubBook(InfoSub::Ref, Book const&) override
    {
        return {};
    }

    bool
    unsubBookInternal(std::uint64_t, Book const&) override
    {
        return {};
    }

    bool
    subTransactions(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubTransactions(std::uint64_t) override
    {
        return {};
    }

    bool
    subRTTransactions(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubRTTransactions(std::uint64_t) override
    {
        return {};
    }

    bool
    subValidations(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubValidations(std::uint64_t) override
    {
        return {};
    }

    bool
    subPeerStatus(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubPeerStatus(std::uint64_t) override
    {
        return {};
    }

    void
    pubPeerStatus(std::function<json::Value()> const&) override
    {
    }

    bool
    subConsensus(InfoSub::Ref) override
    {
        return {};
    }

    bool
    unsubConsensus(std::uint64_t) override
    {
        return {};
    }

    void
    subMPT(InfoSub::Ref, HashSet<MPTID> const&) override
    {
    }

    void
    unsubMPT(InfoSub::Ref, HashSet<MPTID> const&) override
    {
    }

    InfoSub::pointer
    findRpcSub(std::string const&) override
    {
        return {};
    }

    InfoSub::pointer
    addRpcSub(std::string const&, InfoSub::Ref) override
    {
        return {};
    }

    bool
    tryRemoveRpcSub(std::string const&) override
    {
        return {};
    }

    [[nodiscard]] beast::Journal const&
    journal() const override
    {
        return journal_;
    }

private:
    beast::Journal journal_{beast::Journal::getNullSink()};
};

/**
 * A subscriber that drops each message that it receives.
 */
class Subscriber : public InfoSub
{
public:
    /**
     * Makes a subscriber of @p source.
     *
     * @param source The source that the subscriber leaves when it ends.
     * @param canReceiveNotifications The answer of canReceiveNotifications.
     */
    Subscriber(Source& source, bool canReceiveNotifications)
        : InfoSub(source), canReceiveNotifications_(canReceiveNotifications)
    {
    }

    void
    send(json::Value const&, bool) override
    {
    }

    [[nodiscard]] bool
    canReceiveNotifications() const noexcept override
    {
        return canReceiveNotifications_;
    }

private:
    bool canReceiveNotifications_;
};

/**
 * A stream event as a publisher builds it.
 *
 * @return A `ledgerClosed` message with one more member.
 */
json::Value
ledgerEvent()
{
    json::Value event(json::ValueType::Object);
    event[jss::type] = "ledgerClosed";
    event[jss::ledger_index] = 3;
    return event;
}

}  // namespace

// The per-connection subscription cap is enforced by the pure predicate
// exceedsSubscriptionCap(current, additional). Testing it directly (rather than
// by subscribing the real cap through a WebSocket, which would exceed the frame
// limit and drop the connection before the check runs) lets the boundary be
// asserted exactly.
TEST(InfoSubSubscriptionCap, boundary)
{
    constexpr std::size_t cap = kMaxSubscriptionsPerConnection;

    // Empty connection: anything up to the cap is admitted, cap+1 is not.
    EXPECT_FALSE(exceedsSubscriptionCap(0, 0));
    EXPECT_FALSE(exceedsSubscriptionCap(0, cap));
    EXPECT_TRUE(exceedsSubscriptionCap(0, cap + 1));

    // Exactly at the cap: zero more is fine, one more is rejected.
    EXPECT_FALSE(exceedsSubscriptionCap(cap, 0));
    EXPECT_TRUE(exceedsSubscriptionCap(cap, 1));

    // One below the cap: exactly one more reaches the cap; two exceed it.
    EXPECT_FALSE(exceedsSubscriptionCap(cap - 1, 1));
    EXPECT_TRUE(exceedsSubscriptionCap(cap - 1, 2));
}

TEST(InfoSubSubscriptionCap, no_overflow)
{
    constexpr std::size_t cap = kMaxSubscriptionsPerConnection;
    constexpr std::size_t max = std::numeric_limits<std::size_t>::max();

    // current + additional must not wrap: a huge additional is rejected even
    // when current is 0 (the additional > cap term guards the subtraction).
    EXPECT_TRUE(exceedsSubscriptionCap(0, max));
    EXPECT_TRUE(exceedsSubscriptionCap(cap, max));
}

TEST(InfoSubSubscriptionCap, explicit_cap)
{
    // A configured override is honored: the boundary tracks the passed cap, not
    // the built-in default. This is the seam doSubscribe uses to enforce a
    // per-connection cap set via [max_subscriptions_per_connection].
    constexpr std::size_t cap = 5;

    EXPECT_FALSE(exceedsSubscriptionCap(0, cap, cap));
    EXPECT_TRUE(exceedsSubscriptionCap(0, cap + 1, cap));
    EXPECT_FALSE(exceedsSubscriptionCap(cap, 0, cap));
    EXPECT_TRUE(exceedsSubscriptionCap(cap, 1, cap));
    EXPECT_FALSE(exceedsSubscriptionCap(cap - 1, 1, cap));
    EXPECT_TRUE(exceedsSubscriptionCap(cap - 1, 2, cap));

    // The overflow guard still holds with a small explicit cap.
    EXPECT_TRUE(exceedsSubscriptionCap(0, std::numeric_limits<std::size_t>::max(), cap));
}

TEST(InfoSubNotification, moves_a_message_into_a_notification)
{
    // A message can have an `id`, as a `path_find` update has. It is a member as each other one.
    json::Value event = ledgerEvent();
    event[jss::id] = 7;

    json::Value const notification = toNotification(event);
    EXPECT_EQ(notification[jss::jsonrpc], rpc::kJsonRpcVersion);
    EXPECT_EQ(notification[jss::method], "ledgerClosed");
    EXPECT_EQ(notification[jss::params][jss::ledger_index], 3);
    EXPECT_EQ(notification[jss::params][jss::id], 7);
    // Exactly the three members: no `id`, and no `type` in `params`.
    EXPECT_EQ(notification.size(), 3u);
    EXPECT_EQ(notification[jss::params].size(), 2u);

    // The caller keeps a message that it does not move.
    EXPECT_EQ(event[jss::type], "ledgerClosed");
}

TEST(InfoSubNotificationDeathTest, a_message_with_no_string_type_fails_an_assertion)
{
#if defined(NDEBUG) || defined(ENABLE_VOIDSTAR)
    GTEST_SKIP() << "The build has no fatal assertion.";
#else
    json::Value numbered(json::ValueType::Object);
    numbered[jss::type] = 1;

    EXPECT_DEATH((void)toNotification(rpcError(RpcInternal)), "the message has a string type");
    EXPECT_DEATH((void)toNotification(numbered), "the message has a string type");
    EXPECT_DEATH((void)toNotification(json::Value{"text"}), "the message has a string type");
#endif
}

TEST(InfoSubNotification, a_subscriber_receives_notifications_from_version_3)
{
    NullSource source;
    Subscriber const subscriber(source, /*canReceiveNotifications=*/true);

    EXPECT_FALSE(subscriber.receivesNotificationsAt(rpc::kApiInvalidVersion));
    EXPECT_FALSE(subscriber.receivesNotificationsAt(1));
    EXPECT_FALSE(subscriber.receivesNotificationsAt(2));
    EXPECT_TRUE(subscriber.receivesNotificationsAt(rpc::kApiMinimumSpecVersion));
    EXPECT_TRUE(subscriber.receivesNotificationsAt(rpc::kApiMinimumSpecVersion + 1));
}

TEST(InfoSubNotification, a_subscriber_that_can_receive_no_notification_receives_none)
{
    NullSource source;
    Subscriber const subscriber(source, /*canReceiveNotifications=*/false);

    EXPECT_FALSE(subscriber.receivesNotificationsAt(2));
    EXPECT_FALSE(subscriber.receivesNotificationsAt(rpc::kApiMinimumSpecVersion));
}
