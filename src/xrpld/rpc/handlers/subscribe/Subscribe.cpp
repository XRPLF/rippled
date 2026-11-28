#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/RPCSub.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/RPCHelpers.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/InfoSub.h>
#include <xrpl/server/NetworkOPs.h>

#include <cstddef>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace xrpl {

namespace {

// What a `subscribe` request with a `url` that is served at rpc::kApiMinimumSpecVersion or above
// gets for a login that is not in `url_username` and `url_password`.
constexpr auto kUsernameIsRefused = "Field 'username' is not supported. Use 'url_username'.";
constexpr auto kPasswordIsRefused = "Field 'password' is not supported. Use 'url_password'.";
constexpr auto kUrlLoginIsRefused =
    "Field 'url' has a login. Use 'url_username' and 'url_password'.";

/**
 * Names the host and the port of a URL for a log line. The text holds no
 * login, path or query of the URL.
 *
 * @param url The URL of a `subscribe` request.
 * @return The host, followed by a colon and the port when the URL names a
 *         port, or a fixed text when the URL does not parse.
 */
[[nodiscard]] std::string
loggableHostAndPort(std::string const& url)
{
    ParsedUrl parsed;
    if (!parseUrl(parsed, url))
        return "(a URL that does not parse)";
    return parsed.port ? std::format("{}:{}", parsed.domain, *parsed.port) : parsed.domain;
}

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
 * Builds the refusal of a `subscribe` request that names another API version
 * than the version of its subscriber.
 *
 * @param context The request.
 * @param fixed The version of the subscriber.
 * @return The `apiVersionConflict` error.
 */
[[nodiscard]] json::Value
versionConflict(rpc::JsonContext const& context, unsigned int fixed)
{
    // The subscriber of a url is shared, so its message names no remedy.
    auto const message = context.params.isMember(jss::url)
        ? std::format("Subscriptions on this url are served at api_version {}.", fixed)
        : std::format(
              "Subscriptions on this connection are served at api_version {}; use a new "
              "connection.",
              fixed);
    JLOG(context.j.debug()) << "doSubscribe: " << message;
    return rpc::makeError(RpcApiVersionConflict, message);
}

/**
 * Refuses the login of a `subscribe` request with a `url` that is served at
 * rpc::kApiMinimumSpecVersion or above, unless the login is in `url_username`
 * and `url_password`.
 *
 * @param context The request.
 * @param url The text of the `url` member.
 * @return The `invalidParams` error with a message that names the two
 *         members, for the field `username`, the field `password` or a login
 *         inside @p url. Else nullopt.
 */
[[nodiscard]] std::optional<json::Value>
refusedUrlLogin(rpc::JsonContext const& context, std::string const& url)
{
    if (!rpc::isSpecVersion(context.apiVersion))
        return std::nullopt;

    if (context.params.isMember(jss::username))
        return rpc::makeParamError(kUsernameIsRefused);
    if (context.params.isMember(jss::password))
        return rpc::makeParamError(kPasswordIsRefused);
    if (urlHoldsLogin(url))
        return rpc::makeParamError(kUrlLoginIsRefused);

    return std::nullopt;
}

}  // namespace

json::Value
doSubscribe(rpc::JsonContext& context)
{
    if (auto const refused =
            rpc::refusedSubscriptionName(context, rpc::SubscriptionCommand::Subscribe))
        return *refused;

    InfoSub::pointer ispSub;
    // The subscriber of the `url`, if an earlier `subscribe` made it.
    std::shared_ptr<RPCSub> reusedRpcSub;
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
        if (auto const refused = refusedUrlLogin(context, strUrl))
            return *refused;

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
            JLOG(context.j.debug()) << "doSubscribe: building: " << loggableHostAndPort(strUrl);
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
            JLOG(context.j.trace()) << "doSubscribe: reusing: " << loggableHostAndPort(strUrl);
            reusedRpcSub = std::dynamic_pointer_cast<RPCSub>(ispSub);
        }
    }
    else
    {
        ispSub = context.infoSub;
    }

    // Each subscription of one subscriber is served at one API version. The first `subscribe`
    // call for the subscriber fixes it.
    if (auto const claimed = ispSub->claimApiVersion(context.apiVersion); !claimed)
        return versionConflict(context, claimed.error());

    // A refused `subscribe` does not change the login of the subscriber.
    if (reusedRpcSub)
    {
        // The request changes only the part of the login that it has. From
        // rpc::kApiMinimumSpecVersion the login is in `url_username` and `url_password`. Below
        // that version only `username` and `password` change the login of a subscriber.
        bool const spec = rpc::isSpecVersion(context.apiVersion);
        auto const& username = spec ? jss::url_username : jss::username;
        auto const& password = spec ? jss::url_password : jss::password;
        if (context.params.isMember(username))
            reusedRpcSub->setUsername(context.params[username].asString());

        if (context.params.isMember(password))
            reusedRpcSub->setPassword(context.params[password].asString());
    }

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

    HashSet<AccountID> proposedIds;
    HashSet<AccountID> accountIds;

    if (hasProposed)
    {
        if (!context.params[accountsProposed].isArray())
            return rpcError(RpcInvalidParams);

        proposedIds = rpc::parseAccountIds(context.params[accountsProposed]);
        if (proposedIds.empty())
            return rpcError(RpcActMalformed);
    }

    if (hasAccounts)
    {
        if (!context.params[jss::accounts].isArray())
            return rpcError(RpcInvalidParams);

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
        if (!context.app.config().useTxTables())
            return rpcError(RpcNotEnabled);

        context.loadType = resource::kFeeMediumBurdenRpc;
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
    }

    if (context.params.isMember(jss::books))
    {
        if (!context.params[jss::books].isArray())
            return rpcError(RpcInvalidParams);

        // Book subscriptions are tracked separately (OrderBookDB) and are not
        // part of totalSubscriptionCount(), so they are not gated by the
        // per-connection account cap. Each book entry is validated and
        // subscribed below.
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

            context.netOps.subBook(ispSub, book);

            // both_sides is deprecated.
            bool const both =
                j.get(jss::both, false).asBool() || j.get(jss::both_sides, false).asBool();

            if (both)
                context.netOps.subBook(ispSub, reversed(book));

            // state_now is deprecated.
            if (j.get(jss::snapshot, false).asBool() || j.get(jss::state_now, false).asBool())
            {
                context.loadType = resource::kFeeMediumBurdenRpc;
                std::shared_ptr<ReadView const> lpLedger =
                    context.app.getLedgerMaster().getPublishedLedger();
                if (lpLedger)
                {
                    json::Value const jvMarker = json::Value(json::ValueType::Null);
                    json::Value jvOffers(json::ValueType::Object);

                    auto const add = [&](json::StaticString field) {
                        context.netOps.getBookPage(
                            lpLedger,
                            field == jss::asks ? reversed(book) : book,
                            takerID ? *takerID : noAccount(),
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

                    if (both)
                    {
                        add(jss::bids);
                        add(jss::asks);
                    }
                    else
                    {
                        add(jss::offers);
                    }
                }
            }
        }
    }

    if (context.params.isMember(jss::mpt_issuances))
    {
        if (!context.params[jss::mpt_issuances].isArray())
            return rpcError(RpcInvalidParams);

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
