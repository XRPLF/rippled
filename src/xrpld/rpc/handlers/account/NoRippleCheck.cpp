#include <xrpld/rpc/handlers/account/NoRippleCheck.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/detail/RPCHelpers.h>
#include <xrpld/rpc/detail/RPCLedgerHelpers.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/LoadFeeTrack.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace xrpl {

static void
fillTransaction(
    rpc::JsonContext& context,
    json::Value& txArray,
    AccountID const& accountID,
    std::uint32_t& sequence,
    ReadView const& ledger)
{
    txArray[jss::Sequence] = json::UInt(sequence++);
    txArray[jss::Account] = toBase58(accountID);
    auto& fees = ledger.fees();
    // Convert the reference transaction cost in fee units to drops
    // scaled to represent the current fee load.
    txArray[jss::Fee] =
        scaleFeeLoad(fees.base, context.app.getFeeTrack(), fees, false).jsonClipped();
}

namespace detail {

TrustLineRippling
checkTrustLineRippling(
    ReadView const& ledger,
    AccountID const& accountID,
    bool roleGateway,
    UInt256 const& startAfter,
    std::uint64_t startHint,
    std::uint32_t limit,
    std::size_t maxEntries,
    std::function<
        void(std::string const& message, STAmount const& limitAmount, bool noRipple)> const&
        onProblem)
{
    XRPL_ASSERT(
        limit > 0 && maxEntries > 0,
        "xrpl::detail::checkTrustLineRippling : nonzero limit and maxEntries");
    XRPL_ASSERT(onProblem != nullptr, "xrpl::detail::checkTrustLineRippling : onProblem is set");

    // Callers never pass zero (see above). Should one, treat it as one, so the walk still inspects
    // an entry before stopping and has an entry to resume after.
    limit = std::max(limit, std::uint32_t{1});
    maxEntries = std::max(maxEntries, 1uz);

    auto entries = std::size_t{};
    auto found = std::uint32_t{};
    auto last = std::shared_ptr<SLE const>{};
    auto more = false;

    // The callback returns `true` only for the entry after the walk is done,
    // which, with a `limit` of one, stops forEachItemAfter there. That entry
    // shows that more remain, and is not examined.
    forEachItemAfter(ledger, accountID, startAfter, startHint, 1, [&](SLE::ConstRef ownedItem) {
        if (found == limit || entries == maxEntries)
        {
            more = true;
            return true;
        }

        if (!ownedItem)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::detail::checkTrustLineRippling : null SLE");
            return false;
            // LCOV_EXCL_STOP
        }

        ++entries;
        last = ownedItem;

        if (ownedItem->getType() != ltRIPPLE_STATE)
            return false;

        bool const low = accountID == ownedItem->getFieldAmount(sfLowLimit).getIssuer();
        bool const noRipple = ownedItem->isFlag(low ? lsfLowNoRipple : lsfHighNoRipple);

        std::string_view action;
        if (noRipple && roleGateway)
        {
            action = "clear";
        }
        else if (!roleGateway && !noRipple)
        {
            action = "probably set";
        }
        else
        {
            return false;
        }

        STAmount const peerLimit{ownedItem->getFieldAmount(low ? sfHighLimit : sfLowLimit)};
        AccountID const& peer{peerLimit.getIssuer()};
        STAmount limitAmount{ownedItem->getFieldAmount(low ? sfLowLimit : sfHighLimit)};
        limitAmount.get<Issue>().account = peer;
        ++found;

        onProblem(
            std::format(
                "You should {} the no ripple flag on your {} line to {}",
                action,
                to_string(peerLimit.get<Issue>().currency),
                to_string(peer)),
            limitAmount,
            noRipple);
        return false;
    });

    if (!more)
        return {.next = std::nullopt, .entries = entries};
    return {
        .next = std::pair{last->key(), rpc::getOwnerDirPage(ledger, last, accountID)},
        .entries = entries,
    };
}

}  // namespace detail

/**
 * Handle `noripple_check`: report the account's trust lines whose no ripple flag does not suit its
 * role, a page at a time.
 *
 * Request fields: `account`; `ledger_hash` or `ledger_index`; `limit` (optional, the most problems
 * per page); `marker` (optional, resumes a previous page); `role` (`gateway` or `user`);
 * `transactions` (optional, also suggest the transactions that fix each problem).
 *
 * @param context The request's context.
 * @return The problems found, with a `marker` if entries remain, or an error.
 */
json::Value
doNoRippleCheck(rpc::JsonContext& context)
{
    auto const& params(context.params);
    if (!params.isMember(jss::account))
        return rpc::missingFieldError(jss::account);

    if (!params[jss::account].isString())
        return rpc::invalidFieldError(jss::account);

    auto id = parseBase58<AccountID>(params[jss::account].asString());
    if (!id)
    {
        return rpcError(RpcActMalformed);
    }
    auto const accountID{id.value()};

    if (!params.isMember(jss::role))
        return rpc::missingFieldError(jss::role);

    bool roleGateway = false;
    {
        if (!params[jss::role].isString())
            return rpc::expectedFieldError(jss::role, "string");
        std::string const role = params[jss::role].asString();
        if (role == jss::gateway)
        {
            roleGateway = true;
        }
        else if (role != jss::user)
        {
            return rpc::invalidFieldError(jss::role);
        }
    }

    unsigned int limit = 0;
    if (auto err = readLimitField(limit, rpc::tuning::kNoRippleCheck, context))
        return *err;

    std::optional<std::pair<UInt256, std::uint64_t>> marker;
    if (params.isMember(jss::marker))
    {
        if (!params[jss::marker].isString())
            return rpc::expectedFieldError(jss::marker, "string");
        marker = rpc::parseAccountMarker(params[jss::marker].asString());
        if (!marker)
            return rpc::invalidFieldError(jss::marker);
    }

    // API v1 silently accepts any string as `transactions`; v2+ enforces bool.
    if (context.apiVersion > 1u && params.isMember(jss::transactions) &&
        !params[jss::transactions].isBool())
    {
        return rpc::invalidFieldError(jss::transactions);
    }

    bool transactions = false;
    if (params.isMember(jss::transactions))
        transactions = params[jss::transactions].asBool();

    std::shared_ptr<ReadView const> ledger;
    auto result = rpc::lookupLedger(ledger, context);
    if (!ledger)
        return result;

    auto const sle = ledger->read(keylet::account(accountID));
    if (!sle)
        return rpcError(RpcActNotFound);

    if (marker && !rpc::isOnOwnerDirPage(*ledger, accountID, marker->first, marker->second))
        return rpcError(RpcInvalidParams);

    std::uint32_t seq = sle->getFieldU32(sfSequence);

    json::Value& problems = (result[jss::problems] = json::ValueType::Array);

    bool const defaultRipple = sle->isFlag(lsfDefaultRipple);

    json::Value jvTransactions = json::ValueType::Array;

    // The account-level problem is reported on the first page only.
    if (!marker)
    {
        if (defaultRipple && !roleGateway)
        {
            problems.append(
                "You appear to have set your default ripple flag even though you "
                "are not a gateway. This is not recommended unless you are "
                "experimenting");
        }
        else if (roleGateway && !defaultRipple)
        {
            problems.append("You should immediately set your default ripple flag");
            if (transactions)
            {
                json::Value& tx = jvTransactions.append(json::ValueType::Object);
                tx[jss::TransactionType] = jss::AccountSet;
                tx[jss::SetFlag] = 8;
                fillTransaction(context, tx, accountID, seq, *ledger);
            }
        }
    }

    auto const onProblem =
        [&](std::string const& message, STAmount const& limitAmount, bool noRipple) {
            problems.append(message);
            if (!transactions)
                return;

            json::Value& tx = jvTransactions.append(json::ValueType::Object);
            tx[jss::TransactionType] = jss::TrustSet;
            tx[jss::LimitAmount] = limitAmount.getJson(JsonOptions::Values::None);
            tx[jss::Flags] = noRipple ? tfClearNoRipple : tfSetNoRipple;
            fillTransaction(context, tx, accountID, seq, *ledger);
        };

    auto const [startAfter, page] = marker.value_or(std::pair{UInt256{}, std::uint64_t{}});
    auto const walked = detail::checkTrustLineRippling(
        *ledger,
        accountID,
        roleGateway,
        startAfter,
        page,
        limit,
        rpc::tuning::kNoRippleCheckMaxEntries,
        onProblem);

    if (walked.next)
    {
        result[jss::limit] = limit;
        result[jss::marker] = rpc::formatAccountMarker(walked.next->first, walked.next->second);
    }

    if (transactions)
        result[jss::transactions] = std::move(jvTransactions);

    context.loadType = rpc::ownerDirWalkCharge(walked.entries);
    return result;
}

}  // namespace xrpl
