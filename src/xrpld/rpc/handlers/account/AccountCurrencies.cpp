#include <xrpld/rpc/handlers/account/AccountCurrencies.h>

#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/detail/RPCHelpers.h>
#include <xrpld/rpc/detail/RPCLedgerHelpers.h>
#include <xrpld/rpc/detail/TrustLine.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>

#include <rpcspec/Errors.hpp>
#include <rpcspec/handlers/account_currencies/Types.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

namespace xrpl::rpc {

static_assert(
    ::rpc::spec::handlers::account_currencies::kLimitMin == tuning::kAccountCurrencies.rmin);
// The spec does not clamp a limit on xrpld, and fills a missing or null one with its own default,
// which process() replaces with this handler's; so neither the spec's maximum nor its default is
// used.

AccountCurrenciesHandler::AccountCurrenciesHandler(JsonContext& context) : context_(context)
{
}

std::expected<AccountCurrenciesHandler::Output, ::rpc::Status>
AccountCurrenciesHandler::process(Input const& input) const
{
    auto& context = context_.get();

    Output output;
    if (auto const status = getLedger(output.ledger, input.ledger, context);
        status != ::rpc::Status::kOK)
        return std::unexpected{status};
    auto const& ledger = *output.ledger;

    if (!input.account.has_value())
    {
        output.error = RpcActMalformed;
        return output;
    }
    auto const& accountID = *input.account;

    if (!ledger.exists(keylet::account(accountID)))
        return std::unexpected{RpcActNotFound};

    // The spec gives a missing or null limit its own default; use this handler's instead.
    bool const limitGiven =
        context.params.isMember(jss::limit) && !context.params[jss::limit].isNull();
    auto const requested = limitGiven ? input.limit : tuning::kAccountCurrencies.rDefault;
    auto const clamped = clampLimit(requested, tuning::kAccountCurrencies, context.role);

    // The spec rejects a limit of zero. Should one get here, treat it as one, as noripple_check
    // does, so a marker always has an entry to resume after.
    XRPL_ASSERT(clamped > 0, "xrpl::rpc::AccountCurrenciesHandler::process : nonzero limit");
    auto const limit = std::max<std::uint32_t>(clamped, 1);

    auto startAfter = UInt256{};
    auto page = std::uint64_t{};
    if (input.marker.has_value())
    {
        auto const parsed = parseAccountMarker(*input.marker);
        if (!parsed.has_value())
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::rpc::AccountCurrenciesHandler::process : marker validated by the spec");
            return std::unexpected{
                ::rpc::Status{RpcInvalidParams, invalidFieldMessage(jss::marker)}};
            // LCOV_EXCL_STOP
        }
        std::tie(startAfter, page) = *parsed;

        if (!isOnOwnerDirPage(ledger, accountID, startAfter, page))
            return std::unexpected{RpcInvalidParams};
    }

    // An unlimited role may pass UINT_MAX; saturate so `limit + 1` cannot wrap to 0.
    auto const probeLimit =
        limit == std::numeric_limits<decltype(limit)>::max() ? limit : limit + 1;

    auto count = std::uint32_t{};
    auto last = std::shared_ptr<SLE const>{};

    // Adds the currencies of the first `limit` entries; the entry after them only shows that more
    // remain.
    auto const visit = [&](SLE::ConstRef sleCur) {
        if (!sleCur)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::rpc::AccountCurrenciesHandler::process : null SLE");
            return false;
            // LCOV_EXCL_STOP
        }

        // The entry past `limit` must return true: forEachItemAfter counts only entries for which
        // this returns true against probeLimit, so returning false here would walk the rest of the
        // directory.
        if (++count > limit)
            return true;
        if (count == limit)
            last = sleCur;

        if (auto const line = RPCTrustLine::makeItem(accountID, sleCur))
        {
            STAmount const& saBalance = line->getBalance();

            if (saBalance < line->getLimit())
                output.receive.insert(saBalance.get<Issue>().currency);
            if ((-saBalance) < line->getLimitPeer())
                output.send.insert(saBalance.get<Issue>().currency);
        }
        return true;
    };

    // isOnOwnerDirPage has checked the marker, so the walk always finds where to start.
    if (!forEachItemAfter(ledger, accountID, startAfter, page, probeLimit, visit))
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::rpc::AccountCurrenciesHandler::process : marker not found");
        return std::unexpected{RpcInvalidParams};
        // LCOV_EXCL_STOP
    }

    // A marker only if an entry exists past the limit-th; a saturated probeLimit means no paging.
    if (probeLimit > limit && count == probeLimit)
    {
        output.limit = limit;
        output.marker = std::pair{last->key(), getOwnerDirPage(ledger, last, accountID)};
    }

    output.send.erase(badCurrency());
    output.receive.erase(badCurrency());

    // The entry that only shows more remain is not counted.
    context.loadType = ownerDirWalkCharge(std::min(count, limit));
    return output;
}

void
AccountCurrenciesHandler::writeResult(json::Value& value, Output const& output) const
{
    injectLedgerFields(*output.ledger, context_.get(), value);

    if (output.error.has_value())
    {
        injectError(*output.error, value);
        return;
    }

    if (output.marker.has_value())
    {
        value[jss::limit] = output.limit;
        value[jss::marker] = formatAccountMarker(output.marker->first, output.marker->second);
    }

    json::Value& sendCurrencies = (value[jss::send_currencies] = json::ValueType::Array);
    for (auto const& c : output.send)
        sendCurrencies.append(to_string(c));

    json::Value& recvCurrencies = (value[jss::receive_currencies] = json::ValueType::Array);
    for (auto const& c : output.receive)
        recvCurrencies.append(to_string(c));
}

}  // namespace xrpl::rpc
