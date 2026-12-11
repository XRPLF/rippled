// cspell:words isplistener
#pragma once

#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/server/Manifest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace xrpl {

/**
 * Maximum number of subscriptions a single client connection may hold at once.
 *
 * Applies to the account, real-time account, account-history, MPT issuance,
 * and order book subscriptions tracked on one InfoSub (the sets counted by
 * totalSubscriptionCount), bounding both the server-side state one connection
 * can hold and the disconnect-time cleanup of those sets. Generous enough for
 * legitimate power users such as block explorers.
 */
constexpr std::size_t kMaxSubscriptionsPerConnection = 100'000;

/**
 * Whether adding @p additional subscriptions to a connection already holding
 * @p current would exceed the cap.
 *
 * Pure arithmetic split out so it can be unit-tested without a live
 * connection. The first term avoids underflow in the subtraction.
 *
 * @param current    Subscriptions already tracked on the connection.
 * @param additional Subscriptions a request would add.
 * @param cap        The effective per-connection cap. Defaults to the
 * built-in limit; callers may pass a configured override.
 * @return true if the request must be rejected to stay within the cap.
 */
[[nodiscard]] constexpr bool
exceedsSubscriptionCap(
    std::size_t current,
    std::size_t additional,
    std::size_t cap = kMaxSubscriptionsPerConnection)
{
    return additional > cap || current > cap - additional;
}

class InfoSubRequest : public CountedObject<InfoSubRequest>
{
public:
    using Pointer = std::shared_ptr<InfoSubRequest>;

    virtual ~InfoSubRequest() = default;

    /**
     * Closes the request. The `close` subcommand of `path_find` calls this
     * function.
     *
     * @return The status of the request, for the result of the command.
     */
    virtual json::Value
    doClose() = 0;

    /**
     * Reports the status of the request. The `status` subcommand of
     * `path_find` and the `ripple_path_find` command call this function with
     * the parameters of the command as the argument.
     *
     * @return The status of the request, for the result of the command.
     * @note PathRequest, the one implementation, does not read the argument.
     */
    virtual json::Value
    doStatus(json::Value const&) = 0;
};

/**
 * Manages a client's subscription to data feeds.
 *
 * An InfoSub holds a non-owning reference to its `Source` (typically the
 * process-wide `NetworkOPsImp`). The destructor reaches back into the
 * `Source` to remove this subscriber from every server-side subscription
 * map.
 *
 * @note Lifetime contract: every `InfoSub` instance MUST be destroyed
 * before the backing `Source`. NetworkOPsImp shutdown drops all
 * subscriber strong refs before its own teardown to satisfy this.
 * @note Thread-safety: per-instance state is guarded by `lock_`. The
 * destructor reads tracking sets without taking `lock_` because
 * the strong-pointer ref-count is zero at destruction time, so
 * no other thread can be calling the public mutators.
 */
class InfoSub : public CountedObject<InfoSub>
{
public:
    using Pointer = std::shared_ptr<InfoSub>;

    // VFALCO TODO Standardize on the names of weak / strong pointer type
    // aliases.
    using Wptr = std::weak_ptr<InfoSub>;

    using Ref = std::shared_ptr<InfoSub> const&;

    using Consumer = resource::Consumer;

public:
    /**
     * Abstracts the source of subscription data.
     */
    class Source
    {
    public:
        virtual ~Source() = default;

        // For some reason, these were originally called "rt"
        // for "real time". They actually refer to whether
        // you get transactions as they occur or once their
        // results are confirmed
        /**
         * Subscribes @p ispListener to the transactions of each account in
         * @p vnaAccountIDs.
         *
         * @param ispListener The subscriber.
         * @param vnaAccountIDs The accounts to follow.
         * @param realTime True for proposed and validated transactions, false
         *        for validated transactions only.
         */
        virtual void
        subAccount(
            Ref ispListener,
            HardenedHashSet<AccountID> const& vnaAccountIDs,
            bool realTime) = 0;

        /**
         * Removes the subscription of @p isplistener to the transactions of
         * each account in @p vnaAccountIDs, from the subscriber and from the
         * server.
         *
         * @param isplistener The subscriber.
         * @param vnaAccountIDs The accounts to stop.
         * @param realTime True for a subscription to proposed and validated
         *        transactions, false for one to validated transactions only.
         */
        virtual void
        unsubAccount(
            Ref isplistener,
            HardenedHashSet<AccountID> const& vnaAccountIDs,
            bool realTime) = 0;

        /**
         * Removes the account subscriptions of a subscriber from the server
         * only. The subscriber itself is not changed.
         *
         * @param uListener The sequence number of the subscriber.
         * @param vnaAccountIDs The accounts to stop.
         * @param realTime True for a subscription to proposed and validated
         *        transactions, false for one to validated transactions only.
         */
        virtual void
        unsubAccountInternal(
            std::uint64_t uListener,
            HardenedHashSet<AccountID> const& vnaAccountIDs,
            bool realTime) = 0;

        /**
         * subscribe an account's new transactions and retrieve the account's
         * historical transactions
         * @param ispListener The subscriber.
         * @param account The account to follow.
         * @return RpcSuccess if successful, otherwise an error code
         */
        virtual ErrorCodeI
        subAccountHistory(Ref ispListener, AccountID const& account) = 0;

        /**
         * unsubscribe an account's transactions
         * @param ispListener The subscriber.
         * @param account The account of the subscription.
         * @param historyOnly if true, only stop historical transactions
         * @note once a client receives enough historical transactions,
         * it should unsubscribe with historyOnly == true to stop receiving
         * more historical transactions. It will continue to receive new
         * transactions.
         */
        virtual void
        unsubAccountHistory(Ref ispListener, AccountID const& account, bool historyOnly) = 0;

        /**
         * Stops the historical transactions of an account history subscription,
         * and removes the subscription from the server unless @p historyOnly is
         * true. The subscriber itself is not changed.
         *
         * @param uListener The sequence number of the subscriber.
         * @param account The account of the subscription.
         * @param historyOnly If true, only stop the historical transactions.
         */
        virtual void
        unsubAccountHistoryInternal(
            std::uint64_t uListener,
            AccountID const& account,
            bool historyOnly) = 0;

        /**
         * Remove an MPT issuance subscription during InfoSub teardown.
         *
         * Removes only the server-side entry from subMPT_. Does NOT touch
         * InfoSub::mptSubscriptions_ because the InfoSub is being destroyed.
         * Called by ~InfoSub() for each issuance in mptSubscriptions_.
         *
         * @param uListener The sequence number of the subscriber being torn down.
         * @param mptID     The MPT issuance to remove.
         *
         * @note Thread-safety: acquires mptLock_ internally.
         */
        virtual void
        unsubMPTInternal(std::uint64_t uListener, MPTID const& mptID) = 0;

        /**
         * Schedule the server-side teardown of a disconnecting connection's
         * account subscriptions off the destructor thread.
         *
         * The implementation posts a low-priority JobQueue task that erases the
         * entries in bounded chunks, so `~InfoSub` returns immediately instead
         * of running the erase loop inline. The sets are taken by value so the
         * job owns its copies and never references the destroyed `InfoSub`.
         * Cleanup is keyed on `seq` (unique per connection), so deferring it
         * cannot disturb a reconnected client reusing the same accounts.
         *
         * @param seq The disconnecting connection's unique subscription id.
         * @param rtAccounts Real-time account subscriptions to remove.
         * @param normalAccounts Normal account subscriptions to remove.
         * @param historyAccounts Account-history subscriptions to remove.
         *
         * @note The implementing `Source` must outlive any job it posts. If the
         * JobQueue is already stopping (process shutdown), the job is not
         * enqueued; the cleanup is skipped because the server-side maps
         * are about to be destroyed and no publishing can run.
         */
        virtual void
        scheduleAccountCleanup(
            std::uint64_t seq,
            HardenedHashSet<AccountID> rtAccounts,
            HardenedHashSet<AccountID> normalAccounts,
            HardenedHashSet<AccountID> historyAccounts) = 0;

        /**
         * Subscribes @p ispListener to the `ledger` stream.
         *
         * @param ispListener The subscriber.
         * @param jvResult Receives the summary of the last validated ledger and
         *        the range of validated ledgers, where the server has them.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subLedger(Ref ispListener, json::Value& jvResult) = 0;

        /**
         * Removes a subscriber from the `ledger` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubLedger(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to the `book_changes` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subBookChanges(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `book_changes` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubBookChanges(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to the `manifests` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subManifests(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `manifests` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubManifests(std::uint64_t uListener) = 0;

        /**
         * Sends a `manifestReceived` message to each subscriber of the
         * `manifests` stream.
         *
         * @param mo The manifest to publish.
         */
        virtual void
        pubManifest(Manifest const&) = 0;

        /**
         * Subscribes @p ispListener to the `server` stream.
         *
         * @param ispListener The subscriber.
         * @param jvResult Receives the status summary of the server.
         * @param admin Whether the subscriber has the admin role, which selects
         *        what the summary reports.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subServer(Ref ispListener, json::Value& jvResult, bool admin) = 0;

        /**
         * Removes a subscriber from the `server` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubServer(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to one order book.
         *
         * @param ispListener The subscriber.
         * @param book The order book to follow.
         * @return True.
         */
        virtual bool
        subBook(Ref ispListener, Book const&) = 0;

        /**
         * Remove a book subscription for a live subscriber.
         *
         * Clears the book from the subscriber's own tracking set
         * (InfoSub::bookSubscriptions_) and then removes the server-side
         * entry from subBook_. Call this from RPC unsubscribe handlers.
         *
         * @param ispListener The subscriber requesting removal.
         * @param book        The order book to unsubscribe from.
         * @return true if the entry was present and removed, false if the
         * subscriber was not subscribed to @p book.
         *
         * @note Thread-safety: acquires bookLock_ internally.
         * @note Do NOT call from ~InfoSub(). Use unsubBookInternal instead
         * to avoid a redundant write-back to bookSubscriptions_ on a
         * partially-destroyed object.
         */
        virtual bool
        unsubBook(Ref ispListener, Book const&) = 0;

        /**
         * Remove a book subscription during InfoSub teardown.
         *
         * Removes only the server-side entry from subBook_. Does NOT touch
         * InfoSub::bookSubscriptions_ because the InfoSub is being destroyed.
         * Called by ~InfoSub() for each book in bookSubscriptions_.
         *
         * @param uListener The sequence number of the subscriber being torn down.
         * @param book      The order book entry to remove.
         * @return true if the entry was present and removed, false otherwise
         * (e.g., already removed by a concurrent RPC unsubscribe).
         *
         * @note Thread-safety: acquires bookLock_ internally.
         */
        virtual bool
        unsubBookInternal(std::uint64_t uListener, Book const&) = 0;

        /**
         * Subscribes @p ispListener to the `transactions` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subTransactions(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `transactions` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubTransactions(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to the `transactions_proposed` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subRTTransactions(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `transactions_proposed` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubRTTransactions(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to the `validations` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subValidations(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `validations` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubValidations(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to the `peer_status` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subPeerStatus(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `peer_status` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubPeerStatus(std::uint64_t uListener) = 0;

        /**
         * Sends a `peerStatusChange` message to each subscriber of the
         * `peer_status` stream.
         *
         * @param func Builds the members of the message. It is called only when
         *        the stream has a subscriber.
         */
        virtual void
        pubPeerStatus(std::function<json::Value()> const&) = 0;

        /**
         * Subscribes @p ispListener to the `consensus` stream.
         *
         * @param ispListener The subscriber.
         * @return True if the subscription is new, false if the subscriber
         *         already had it.
         */
        virtual bool
        subConsensus(Ref ispListener) = 0;

        /**
         * Removes a subscriber from the `consensus` stream.
         *
         * @param uListener The sequence number of the subscriber.
         * @return True if the subscription was there, false if the subscriber
         *         did not have it.
         */
        virtual bool
        unsubConsensus(std::uint64_t uListener) = 0;

        /**
         * Subscribes @p ispListener to the transactions of each MPT issuance in
         * @p mptIDs.
         *
         * @param ispListener The subscriber.
         * @param mptIDs The issuances to follow.
         */
        virtual void
        subMPT(InfoSub::Ref ispListener, HardenedHashSet<MPTID> const& mptIDs) = 0;

        /**
         * Removes the subscription of @p ispListener to the transactions of
         * each MPT issuance in @p mptIDs, from the subscriber and from the
         * server.
         *
         * @param ispListener The subscriber.
         * @param mptIDs The issuances to stop.
         */
        virtual void
        unsubMPT(InfoSub::Ref ispListener, HardenedHashSet<MPTID> const& mptIDs) = 0;

        // VFALCO TODO Remove
        //             This was added for one particular partner, it
        //             "pushes" subscription data to a particular URL.
        //
        /**
         * Finds the subscriber that receives its messages at @p strUrl.
         *
         * @param strUrl The URL of the subscriber.
         * @return The subscriber, or null when @p strUrl has none.
         */
        virtual Pointer
        findRpcSub(std::string const& strUrl) = 0;

        /**
         * Registers @p rspEntry as the subscriber for @p strUrl. A subscriber
         * that @p strUrl already has stays registered.
         *
         * @param strUrl The URL of the subscriber.
         * @param rspEntry The subscriber to register.
         * @return @p rspEntry.
         */
        virtual Pointer
        addRpcSub(std::string const& strUrl, Ref rspEntry) = 0;

        /**
         * Removes the subscriber for @p strUrl when it has no subscription to
         * a stream.
         *
         * @param strUrl The URL of the subscriber.
         * @return True when the subscriber was removed. False when @p strUrl
         *         has no subscriber, or when the subscriber still has a
         *         subscription to a stream.
         */
        virtual bool
        tryRemoveRpcSub(std::string const& strUrl) = 0;

        /**
         * Journal used by InfoSub for diagnostics that occur after the
         * owning subsystem (e.g. application-level Logs) is the only
         * surviving sink, primarily destructor-time cleanup failures.
         *
         * @return The journal.
         */
        [[nodiscard]] virtual beast::Journal const&
        journal() const = 0;
    };

public:
    /**
     * Constructs a subscriber with a default resource consumer, and gives it
     * a sequence number.
     *
     * @param source The source of subscription data. It must outlive this
     *        subscriber.
     */
    InfoSub(Source& source);

    /**
     * Constructs a subscriber and gives it a sequence number.
     *
     * @param source The source of subscription data. It must outlive this
     *        subscriber.
     * @param consumer The resource consumer of the subscriber.
     */
    InfoSub(Source& source, Consumer consumer);

    /**
     * Removes this subscriber from the subscription maps of the Source.
     *
     * The destructor removes the stream, MPT issuance and book entries
     * before it returns. It gives the account sets to
     * Source::scheduleAccountCleanup. An exception from one step goes to the
     * log of Source::journal, and the subsequent steps run.
     */
    virtual ~InfoSub();

    /**
     * Returns the resource consumer of this subscriber.
     *
     * @return The consumer that the constructor received, or the default
     *         consumer when the constructor received none.
     */
    Consumer&
    getConsumer();

    /**
     * Delivers a message to this subscriber.
     *
     * @param jvObj The message.
     * @param broadcast False for a `path_find` update, true for each other
     *        message. The value does not change the message. An implementation
     *        can use it to select the level of its log line.
     */
    virtual void
    send(json::Value const& jvObj, bool broadcast) = 0;

    /**
     * Returns the sequence number of this subscriber.
     *
     * @return The number that the constructor assigned. The Source uses it as
     *         the key of this subscriber in its subscription maps.
     */
    [[nodiscard]] std::uint64_t
    getSeq() const;

    /**
     * Return the number of subscriptions currently tracked on this
     * connection.
     *
     * The combined size of the per-connection account, real-time account,
     * account-history, and MPT issuance subscription sets. `doSubscribe` reads
     * this to enforce the per-connection subscription cap before admitting more.
     *
     * @return The total tracked subscription count for this connection.
     *
     * @note Thread-safe: takes `lock_` for the read; read-only.
     */
    [[nodiscard]] std::size_t
    totalSubscriptionCount() const;

    /**
     * Enforce the cap and reserve a request's net-new accounts, atomically.
     *
     * Under one hold of `lock_`: count the net-new entries in the two sets,
     * check the total against @p cap, and insert them only if it fits.
     * All-or-nothing. Doing check and insert together stops two concurrent
     * requests sharing an InfoSub (the admin subscribe-by-url path) from both
     * passing the check before either records its accounts. The server-side
     * maps are populated afterwards by subAccount, whose re-insert is a no-op.
     * An admin sending two concurrent requests through subscribe-by-url can
     * still end up with subscriptions above the limit. That is acceptable: a
     * normal user cannot do it, and an admin exceeding their own limit causes
     * no harm.
     *
     * @param proposedAccounts Real-time (accounts_proposed) ids to reserve.
     * @param normalAccounts   Normal (accounts) ids to reserve.
     * @param cap              The effective per-connection cap.
     * @return true if reserved; false if the request must be rejected.
     * @note Thread-safe: takes `lock_`.
     */
    [[nodiscard]] bool
    tryReserveAccountSubscriptions(
        HardenedHashSet<AccountID> const& proposedAccounts,
        HardenedHashSet<AccountID> const& normalAccounts,
        std::size_t cap);

    /**
     * Enforce the cap and reserve a request's net-new MPT issuances, atomically.
     *
     * The MPT analogue of tryReserveAccountSubscriptions: under one hold of
     * `lock_`, count the net-new issuances, check the total against @p cap, and
     * insert them only if it fits. All-or-nothing, so a rejected request records
     * nothing. Doing check and insert together stops two concurrent requests
     * sharing an InfoSub (the admin subscribe-by-url path) from both passing the
     * check before either records its issuances. The server-side map is
     * populated afterwards by subMPT; its re-insert shares the accepted
     * race documented on tryReserveAccountSubscriptions.
     *
     * @param mptIDs The MPT issuance ids to reserve.
     * @param cap    The effective per-connection cap.
     * @return true if reserved; false if the request must be rejected.
     * @note Thread-safe: takes `lock_`.
     */
    [[nodiscard]] bool
    tryReserveMPTSubscriptions(HardenedHashSet<MPTID> const& mptIDs, std::size_t cap);

    /**
     * Enforce the cap and reserve a request's net-new order books, atomically.
     *
     * The book analogue of tryReserveAccountSubscriptions: under one hold of
     * `lock_`, count the net-new books, check the total against @p cap, and
     * insert them only if it fits. All-or-nothing, so a rejected request records
     * nothing. The server-side map is populated afterwards by subBook; its
     * call back into insertBookSubscription shares the accepted race
     * documented on tryReserveAccountSubscriptions.
     *
     * @param books The order books to reserve. A `both` entry in the request
     *              contributes the book and its reverse.
     * @param cap   The effective per-connection cap.
     * @return true if reserved; false if the request must be rejected.
     * @note Thread-safe: takes `lock_`.
     */
    [[nodiscard]] bool
    tryReserveBookSubscriptions(HardenedHashSet<Book> const& books, std::size_t cap);

    /**
     * Whether this connection already tracks an account-history for @p account.
     *
     * `doSubscribe` reads this to charge the cap for an account_history_tx_stream
     * only when it is net-new, matching the account branches.
     *
     * @param account The account an account_history_tx_stream would add.
     * @return true if @p account is already in the account-history set.
     * @note Thread-safe: takes `lock_`; read-only.
     */
    [[nodiscard]] bool
    hasAccountHistorySubscription(AccountID const& account) const;

    /**
     * Does nothing.
     *
     * @note No code in `src` or `include` calls this function.
     */
    void
    onSendEmpty();

    /**
     * Records that this subscriber follows the transactions of @p account.
     *
     * @param account The account.
     * @param rt True for the set of real-time subscriptions, false for the
     *        set of normal subscriptions.
     * @note The function does not test the subscription cap.
     * @note Idempotent: an account that the set already has stays as it is.
     * @note Thread-safe: takes `lock_`.
     */
    void
    insertSubAccountInfo(AccountID const& account, bool rt);

    /**
     * Removes @p account from the accounts that this subscriber follows.
     *
     * @param account The account.
     * @param rt True for the set of real-time subscriptions, false for the
     *        set of normal subscriptions.
     * @note No-op if the set does not have @p account.
     * @note Thread-safe: takes `lock_`.
     */
    void
    deleteSubAccountInfo(AccountID const& account, bool rt);

    /**
     * Record that this subscriber is following @p book.
     *
     * Called by NetworkOPsImp::subBook so that ~InfoSub() can issue a
     * matching unsubBook for every book this subscriber is tracking,
     * keeping per-subscriber state symmetric with the server-side map.
     * The subscribe RPC handler reserves books against the per-connection cap
     * through tryReserveBookSubscriptions first, so for that path this call
     * is a no-op.
     *
     * @param book The order book this subscriber has just subscribed to.
     * @note Idempotent: re-inserting an already-tracked book is a no-op.
     * @note Thread-safe: takes InfoSub::lock_.
     */
    void
    insertBookSubscription(Book const& book);

    /**
     * Stop tracking @p book for this subscriber.
     *
     * Called by the unsubscribe RPC handler so that the book is not
     * re-unsubscribed by ~InfoSub(). Pairs with insertBookSubscription.
     *
     * @param book The order book to forget.
     * @note No-op if @p book was not previously inserted.
     * @note Thread-safe: takes InfoSub::lock_.
     */
    void
    deleteBookSubscription(Book const& book);

    /**
     * Records that this subscriber follows the history of @p account.
     *
     * @param account The account.
     * @return True if the account is new to the set. False if this subscriber
     *         already had a subscription to the history of this account.
     * @note The function does not test the subscription cap.
     * @note Thread-safe: takes `lock_`.
     */
    bool
    insertSubAccountHistory(AccountID const& account);

    /**
     * Removes @p account from the account-history set of this subscriber.
     *
     * @param account The account.
     * @note No-op if the set does not have @p account.
     * @note Thread-safe: takes `lock_`.
     */
    void
    deleteSubAccountHistory(AccountID const& account);

    /**
     * Releases the `path_find` request that this subscriber holds, if it
     * holds one.
     *
     * @note The function does not take `lock_`.
     */
    void
    clearRequest();

    /**
     * Sets the `path_find` request of this subscriber. The subscriber
     * releases the request that it held before.
     *
     * @param req The request to hold.
     * @note The function does not take `lock_`.
     */
    void
    setRequest(std::shared_ptr<InfoSubRequest> const& req);

    /**
     * Returns the `path_find` request of this subscriber.
     *
     * @return The request, or null when the subscriber holds none.
     * @note The function does not take `lock_`.
     */
    std::shared_ptr<InfoSubRequest> const&
    getRequest();

    /**
     * Sets the API version of this subscriber.
     *
     * @param apiVersion The version.
     * @note The function does not take `lock_`.
     */
    void
    setApiVersion(unsigned int apiVersion);

    /**
     * Returns the API version of this subscriber.
     *
     * @return The version that setApiVersion set.
     * @note The function asserts that the version is above 0. The version is
     *       0 until a call of setApiVersion.
     * @note The function does not take `lock_`.
     */
    [[nodiscard]] unsigned int
    getApiVersion() const noexcept;

    /**
     * Records that this subscriber follows the MPT issuance @p mptID.
     *
     * @param mptID The issuance.
     * @note The function does not test the subscription cap.
     * @note Idempotent: an issuance that the set already has stays as it is.
     * @note Thread-safe: takes `lock_`.
     */
    void
    insertSubMPTInfo(MPTID const& mptID);

    /**
     * Removes @p mptID from the MPT issuances that this subscriber follows.
     *
     * @param mptID The issuance.
     * @note No-op if the set does not have @p mptID.
     * @note Thread-safe: takes `lock_`.
     */
    void
    deleteSubMPTInfo(MPTID const& mptID);

protected:
    // Mutable so the read-only totalSubscriptionCount() accessor can lock it
    // from a const method; locking semantics are otherwise unchanged.
    mutable std::mutex lock_;

private:
    // The lock type guarding this instance's subscription sets.
    using ScopedLock = std::scoped_lock<decltype(lock_)>;

    /**
     * The combined tally the per-connection cap is enforced against.
     *
     * @param lock Proof that `lock_` is held; unused otherwise.
     * @return The sum of the sizes of the account, real-time account,
     *         account-history and MPT issuance sets.
     */
    [[nodiscard]] std::size_t
    subscriptionCount(ScopedLock const& lock) const;

    Consumer consumer_;
    Source& source_;
    HardenedHashSet<AccountID> realTimeSubscriptions_;
    HardenedHashSet<AccountID> normalSubscriptions_;
    std::shared_ptr<InfoSubRequest> request_;
    std::uint64_t seq_;
    HardenedHashSet<AccountID> accountHistorySubscriptions_;
    HardenedHashSet<Book> bookSubscriptions_;
    HardenedHashSet<MPTID> mptSubscriptions_;
    unsigned int apiVersion_ = 0;

    /**
     * Returns the next sequence number for a subscriber.
     *
     * @return The value of a counter of the process after an increment. The
     *         first result is 1.
     * @note The counter has 64 bits, but the return type is `int`.
     * @note Thread-safe: the counter is atomic.
     */
    static int
    assignId()
    {
        static std::atomic<std::uint64_t> kID(0);
        return ++kID;
    }
};

}  // namespace xrpl
