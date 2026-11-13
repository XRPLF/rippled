#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/RPCSub.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/RPCHelpers.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/InfoSub.h>
#include <xrpl/server/NetworkOPs.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

/**
 * Test whether admitting `additional` subscriptions would exceed the cap.
 *
 * @param ispSub     The connection's InfoSub, queried for its current count.
 * @param additional Number of new items this branch would add.
 * @param cap        The effective per-connection cap for this request.
 * @return true if the request must be rejected to stay within the cap.
 */
[[nodiscard]] bool
wouldExceedSubscriptionCap(InfoSub::Ref ispSub, std::size_t additional, std::size_t cap)
{
    return exceedsSubscriptionCap(ispSub->totalSubscriptionCount(), additional, cap);
}

/**
 * One entry of a subscribe request's `books` array, after validation.
 *
 * Carried from the parse phase to the snapshot render phase, so each entry
 * renders exactly as it was specified: with its own taker and its own sides.
 */
struct BookRequest
{
    Book book;
    std::optional<AccountID> taker;
    bool both = false;
    bool snapshot = false;
};

/**
 * Count the order book snapshots a request entry renders.
 *
 * @return 0 without `snapshot`, 1 for one side, 2 when `both` sides are
 *         requested.
 */
[[nodiscard]] std::size_t
countSnapshots(BookRequest const& request)
{
    if (!request.snapshot)
        return 0;
    return request.both ? 2 : 1;
}

/**
 * Handle the `account_history_tx_stream` field of a subscribe request.
 *
 * The stream is experimental and restricted to admin connections.
 *
 * @param context         The request context; its load type may be raised.
 * @param ispSub          The connection's InfoSub to subscribe.
 * @param subscriptionCap The effective per-connection cap for this request.
 * @param jvResult        The response under construction; gains a warning on
 *                        success.
 * @return The error response if the request must be rejected, otherwise
 *         std::nullopt.
 */
[[nodiscard]] std::optional<json::Value>
subscribeAccountHistory(
    rpc::JsonContext& context,
    InfoSub::Ref ispSub,
    std::size_t subscriptionCap,
    json::Value& jvResult)
{
    if (context.role != Role::ADMIN)
        return rpcError(RpcNoPermission);

    if (!context.app.config().useTxTables())
        return rpcError(RpcNotEnabled);

    context.loadType = std::max(context.loadType, resource::kFeeMediumBurdenRpc);
    auto const& req = context.params[jss::account_history_tx_stream];
    if (!req.isMember(jss::account) || !req[jss::account].isString())
        return rpcError(RpcInvalidParams);

    auto const id = parseBase58<AccountID>(req[jss::account].asString());
    if (!id)
        return rpcError(RpcInvalidParams);

    // Charge the cap only when net-new, like the account branches. Not
    // atomic here (subAccountHistory does its own dup-detecting insert), but
    // a concurrent race adds at most one entry, so the overshoot is trivial.
    std::size_t const historyCharge = ispSub->hasAccountHistorySubscription(*id) ? 0 : 1;
    if (wouldExceedSubscriptionCap(ispSub, historyCharge, subscriptionCap))
        return rpc::makeParamError("Too many subscriptions for this connection.");

    if (auto const result = context.netOps.subAccountHistory(ispSub, *id); result != RpcSuccess)
    {
        return rpcError(result);
    }

    jvResult[jss::warning] =
        "account_history_tx_stream is an experimental feature and likely "
        "to be removed in the future";
    JLOG(context.j.debug()) << "doSubscribe: account_history_tx_stream: " << toBase58(*id);

    return std::nullopt;
}

}  // namespace

json::Value
doSubscribe(rpc::JsonContext& context)
{
    InfoSub::pointer ispSub;
    json::Value jvResult(json::ValueType::Object);

    if (!context.infoSub && !context.params.isMember(jss::url))
    {
        // Must be a JSON-RPC call.
        JLOG(context.j.info()) << "doSubscribe: RPC subscribe requires a url";
        return rpcError(RpcInvalidParams);
    }

    if (context.params.isMember(jss::url))
    {
        if (context.role != Role::ADMIN)
            return rpcError(RpcNoPermission);

        std::string const strUrl = context.params[jss::url].asString();
        std::string strUsername = context.params.isMember(jss::url_username)
            ? context.params[jss::url_username].asString()
            : "";
        std::string strPassword = context.params.isMember(jss::url_password)
            ? context.params[jss::url_password].asString()
            : "";

        // DEPRECATED
        if (context.params.isMember(jss::username))
            strUsername = context.params[jss::username].asString();

        // DEPRECATED
        if (context.params.isMember(jss::password))
            strPassword = context.params[jss::password].asString();

        ispSub = context.netOps.findRpcSub(strUrl);
        if (!ispSub)
        {
            JLOG(context.j.debug()) << "doSubscribe: building: " << strUrl;
            try
            {
                auto const rspSub = makeRPCSub(
                    context.app.getOPs(),
                    context.app.getIOContext(),
                    context.app.getJobQueue(),
                    strUrl,
                    strUsername,
                    strPassword,
                    context.app);
                ispSub =
                    context.netOps.addRpcSub(strUrl, std::dynamic_pointer_cast<InfoSub>(rspSub));
            }
            catch (std::runtime_error const& ex)
            {
                return rpc::makeParamError(ex.what());
            }
        }
        else
        {
            JLOG(context.j.trace()) << "doSubscribe: reusing: " << strUrl;

            if (auto const rpcSub = std::dynamic_pointer_cast<RPCSub>(ispSub))
            {
                // Why do we need to check isMember against jss::username and
                // jss::password here instead of just setting the username and
                // the password? What about url_username and url_password?
                if (context.params.isMember(jss::username))
                    rpcSub->setUsername(strUsername);

                if (context.params.isMember(jss::password))
                    rpcSub->setPassword(strPassword);
            }
        }
    }
    else
    {
        ispSub = context.infoSub;
    }
    ispSub->setApiVersion(context.apiVersion);

    // Effective per-connection subscription cap: a configured override if set,
    // otherwise the built-in default. Resolved once and reused by every branch.
    std::size_t const subscriptionCap =
        context.app.config().maxSubscriptionsPerConnection.value_or(kMaxSubscriptionsPerConnection);

    if (context.params.isMember(jss::streams))
    {
        if (!context.params[jss::streams].isArray())
        {
            JLOG(context.j.info()) << "doSubscribe: streams requires an array.";
            return rpcError(RpcInvalidParams);
        }

        for (auto const& it : context.params[jss::streams])
        {
            if (!it.isString())
                return rpcError(RpcStreamMalformed);

            std::string const streamName = it.asString();
            if (streamName == "server")
            {
                context.netOps.subServer(ispSub, jvResult, context.role == Role::ADMIN);
            }
            else if (streamName == "ledger")
            {
                context.netOps.subLedger(ispSub, jvResult);
            }
            else if (streamName == "book_changes")
            {
                context.netOps.subBookChanges(ispSub);
            }
            else if (streamName == "manifests")
            {
                context.netOps.subManifests(ispSub);
            }
            else if (streamName == "transactions")
            {
                context.netOps.subTransactions(ispSub);
            }
            else if (
                streamName == "transactions_proposed" ||
                streamName == "rt_transactions")  // DEPRECATED
            {
                context.netOps.subRTTransactions(ispSub);
            }
            else if (streamName == "validations")
            {
                context.netOps.subValidations(ispSub);
            }
            else if (streamName == "peer_status")
            {
                if (context.role != Role::ADMIN)
                    return rpcError(RpcNoPermission);
                context.netOps.subPeerStatus(ispSub);
            }
            else if (streamName == "consensus")
            {
                context.netOps.subConsensus(ispSub);
            }
            else
            {
                return rpcError(RpcStreamMalformed);
            }
        }
    }

    // Parse the proposed (real-time) and normal account sets first, then check
    // the cap against their COMBINED net-new total before subscribing either.
    // This keeps the account pair all-or-nothing: it never subscribes one set
    // and then rejects on the other. Other fields (streams, account_history and
    // mpt_issuances) are still checked and subscribed independently, as they
    // always have been, so a later field can be rejected after an earlier one
    // subscribed. The cap counts only NET-NEW accounts (those not already
    // tracked on this connection), so re-subscribing accounts already held is
    // never wrongly rejected.
    auto const accountsProposed = context.params.isMember(jss::accounts_proposed)
        ? jss::accounts_proposed
        : jss::rt_accounts;  // DEPRECATED
    bool const hasProposed = context.params.isMember(accountsProposed);
    bool const hasAccounts = context.params.isMember(jss::accounts);

    HardenedHashSet<AccountID> proposedIds;
    HardenedHashSet<AccountID> accountIds;

    // Accounts and MPT issuances named so far, charged before each list is parsed.
    std::size_t entryCount{};

    if (hasProposed)
    {
        if (!context.params[accountsProposed].isArray())
            return rpcError(RpcInvalidParams);

        entryCount += context.params[accountsProposed].size();
        context.loadType = std::max(context.loadType, rpc::subscriptionListCharge(entryCount));
        proposedIds = rpc::parseAccountIds(context.params[accountsProposed]);
        if (proposedIds.empty())
            return rpcError(RpcActMalformed);
    }

    if (hasAccounts)
    {
        if (!context.params[jss::accounts].isArray())
            return rpcError(RpcInvalidParams);

        entryCount += context.params[jss::accounts].size();
        context.loadType = std::max(context.loadType, rpc::subscriptionListCharge(entryCount));
        accountIds = rpc::parseAccountIds(context.params[jss::accounts]);
        if (accountIds.empty())
            return rpcError(RpcActMalformed);
    }

    if (hasProposed || hasAccounts)
    {
        // Atomic check-and-reserve, so two concurrent requests sharing this
        // InfoSub (admin subscribe-by-url) cannot both pass the cap check.
        if (!ispSub->tryReserveAccountSubscriptions(proposedIds, accountIds, subscriptionCap))
            return rpc::makeParamError("Too many subscriptions for this connection.");
    }

    if (hasProposed)
        context.netOps.subAccount(ispSub, proposedIds, true);

    if (hasAccounts)
    {
        context.netOps.subAccount(ispSub, accountIds, false);
        JLOG(context.j.debug()) << "doSubscribe: accounts: " << accountIds.size();
    }

    if (context.params.isMember(jss::account_history_tx_stream))
    {
        if (auto error = subscribeAccountHistory(context, ispSub, subscriptionCap, jvResult))
            return *error;
    }

    if (context.params.isMember(jss::books))
    {
        if (!context.params[jss::books].isArray())
            return rpcError(RpcInvalidParams);

        // Reject an oversized array before buffering any entries. A request never needs more
        // entries than the books one connection may hold plus the snapshots one request may render:
        // every entry past that is a duplicate subscribing nothing new, or a
        // snapshot the budget check below rejects anyway.
        if (context.params[jss::books].size() > subscriptionCap &&
            context.params[jss::books].size() - subscriptionCap >
                rpc::tuning::kMaxSubscribeBookSnapshots)
            return rpc::makeParamError("Too many book entries in one request.");

        // Parse and validate every entry before subscribing to any, so a
        // malformed entry rejects the whole request and records nothing.
        std::vector<BookRequest> requests;
        for (auto& j : context.params[jss::books])
        {
            if (!j.isObject() || !j.isMember(jss::taker_pays) || !j.isMember(jss::taker_gets) ||
                !j[jss::taker_pays].isObjectOrNull() || !j[jss::taker_gets].isObjectOrNull())
                return rpcError(RpcInvalidParams);

            Book book;

            if (auto const err = rpc::parseSubUnsubJson(book.in, j, jss::taker_pays, context.j);
                err != RpcSuccess)
                return rpcError(err);

            if (auto const err = rpc::parseSubUnsubJson(book.out, j, jss::taker_gets, context.j);
                err != RpcSuccess)
                return rpcError(err);

            if (book.in == book.out)
            {
                JLOG(context.j.info()) << "taker_gets same as taker_pays.";
                return rpcError(RpcBadMarket);
            }

            std::optional<AccountID> takerID;

            if (j.isMember(jss::taker))
            {
                if (!j[jss::taker].isString())
                    return rpcError(RpcActMalformed);
                takerID = parseBase58<AccountID>(j[jss::taker].asString());
                if (!takerID)
                    return rpcError(RpcActMalformed);
            }

            if (j.isMember(jss::domain))
            {
                UInt256 domain;
                if (!j[jss::domain].isString() || !domain.parseHex(j[jss::domain].asString()))
                {
                    return rpcError(RpcDomainMalformed);
                }

                book.domain = domain;
            }

            if (!isConsistent(book))
            {
                JLOG(context.j.warn()) << "Bad market: " << book;
                return rpcError(RpcBadMarket);
            }

            // both_sides is deprecated.
            bool const both = (j.isMember(jss::both) && j[jss::both].asBool()) ||
                (j.isMember(jss::both_sides) && j[jss::both_sides].asBool());

            // state_now is deprecated.
            bool const snapshot = (j.isMember(jss::snapshot) && j[jss::snapshot].asBool()) ||
                (j.isMember(jss::state_now) && j[jss::state_now].asBool());

            requests.emplace_back(std::move(book), takerID, both, snapshot);
        }

        // Bound the snapshot work before rendering any of it. Each page reads
        // up to kBookOffers.rDefault offers from the ledger and adds them to
        // the response, so the page count, not the entry count, is what
        // limits the cost of one request. Entries repeating a book render
        // their own snapshots, so each one counts the pages it will render.
        std::size_t const snapshotCount = std::ranges::fold_left(
            requests | std::views::transform(countSnapshots), std::size_t{0}, std::plus{});

        if (snapshotCount > rpc::tuning::kMaxSubscribeBookSnapshots)
            return rpc::makeParamError("Too many book snapshots in one request.");

        // The set deduplicates entries naming the same book, so a repeated
        // book is subscribed, and charged against the connection cap, once.
        HardenedHashSet<Book> books;
        for (auto const& request : requests)
        {
            books.insert(request.book);
            if (request.both)
                books.insert(reversed(request.book));
        }

        // Books share the per-connection cap with the account and MPT
        // branches. Atomic check-and-reserve, so two concurrent requests
        // sharing this InfoSub (admin subscribe-by-url) cannot both pass.
        // An admin sending two concurrent requests through subscribe-by-url
        // can still end up above the limit. That is acceptable: a normal user
        // cannot do it, and an admin exceeding their own limit causes no
        // harm. See tryReserveAccountSubscriptions in InfoSub.h.
        if (!ispSub->tryReserveBookSubscriptions(books, subscriptionCap))
            return rpc::makeParamError("Too many subscriptions for this connection.");

        for (auto const& book : books)
            context.netOps.subBook(ispSub, book);

        if (snapshotCount > 0)
        {
            std::shared_ptr<ReadView const> lpLedger =
                context.app.getLedgerMaster().getPublishedLedger();
            if (lpLedger)
            {
                json::Value const jvMarker = json::Value(json::ValueType::Null);
                json::Value jvOffers(json::ValueType::Object);

                // Each page costs what one book_offers call costs. Charging
                // per page, rather than once per request, makes a request
                // that renders many pages drain the client's resource balance
                // in proportion to the work it caused.
                auto const renderPage = [&](BookRequest const& request, json::StaticString field) {
                    context.consumer.charge(resource::kFeeMediumBurdenRpc);
                    context.netOps.getBookPage(
                        lpLedger,
                        field == jss::asks ? reversed(request.book) : request.book,
                        request.taker ? *request.taker : noAccount(),
                        false,
                        rpc::tuning::kBookOffers.rDefault,
                        jvMarker,
                        jvOffers);

                    if (jvResult.isMember(field))
                    {
                        json::Value& results(jvResult[field]);
                        for (auto const& e : jvOffers[jss::offers])
                            results.append(e);
                    }
                    else
                    {
                        jvResult[field] = jvOffers[jss::offers];
                    }
                };

                for (auto const& request : requests)
                {
                    if (!request.snapshot)
                        continue;

                    if (request.both)
                    {
                        renderPage(request, jss::bids);
                        renderPage(request, jss::asks);
                    }
                    else
                    {
                        renderPage(request, jss::offers);
                    }
                }
            }
        }
    }

    if (context.params.isMember(jss::mpt_issuances))
    {
        if (!context.params[jss::mpt_issuances].isArray())
            return rpcError(RpcInvalidParams);

        entryCount += context.params[jss::mpt_issuances].size();
        context.loadType = std::max(context.loadType, rpc::subscriptionListCharge(entryCount));
        auto const ids = rpc::parseMPTIssuanceIDs(context.params[jss::mpt_issuances]);
        if (ids.empty())
            return rpcError(RpcInvalidParams);

        // MPT issuance subscriptions are tracked per connection (and counted by
        // totalSubscriptionCount), so they are capped like the account branches:
        // an atomic check-and-reserve of the net-new issuances, all-or-nothing.
        if (!ispSub->tryReserveMPTSubscriptions(ids, subscriptionCap))
            return rpc::makeParamError("Too many subscriptions for this connection.");

        context.netOps.subMPT(ispSub, ids);
        JLOG(context.j.debug()) << "doSubscribe: mpts: " << ids.size();
    }

    return jvResult;
}

}  // namespace xrpl
