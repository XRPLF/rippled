#include <xrpl/tx/invariants/FirewallInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/FirewallLimitHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAccount.h>  // IWYU pragma: keep
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl {

void
ValidFirewall::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (after && after->getType() == ltFIREWALL)
        firewalls_.emplace_back(before, after);
}

bool
ValidFirewall::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const,
    ReadView const&,
    beast::Journal const& j)
{
    // A firewall cannot exist unless the amendment is enabled, so the amendment
    // needs no separate check here.
    return std::ranges::all_of(firewalls_, [&j](auto const& entry) {
        auto const& [before, after] = entry;
        if (!after->isFieldPresent(sfOwner) || !after->isFieldPresent(sfCounterparty))
        {
            JLOG(j.fatal()) << "Invariant failed: a firewall is missing its owner "
                               "or its counterparty";
            return false;
        }

        if (after->getAccountID(sfOwner) == after->getAccountID(sfCounterparty))
        {
            JLOG(j.fatal()) << "Invariant failed: a firewall's counterparty is its owner";
            return false;
        }

        if (before && before->getAccountID(sfOwner) != after->getAccountID(sfOwner))
        {
            JLOG(j.fatal()) << "Invariant failed: a firewall's owner changed";
            return false;
        }

        return true;
    });
}

namespace {

// The limit fields an entry of this type can carry.
std::vector<SField const*>
limitFieldsOf(LedgerEntryType type)
{
    switch (type)
    {
        case ltACCOUNT_ROOT:
        case ltMPTOKEN:
            return {&sfFirewallLimit};
        case ltRIPPLE_STATE:
            return {&sfLowFirewallLimit, &sfHighFirewallLimit};
        default:
            return {};
    }
}

// The account whose limit the field of the entry is: the AccountRoot's or
// MPToken's account, or the issuer of the line side's trust limit.
AccountID
limitOwner(SLE const& sle, SField const& field)
{
    if (sle.getType() != ltRIPPLE_STATE)
        return sle.getAccountID(sfAccount);
    return sle.getFieldAmount(&field == &sfLowFirewallLimit ? sfLowLimit : sfHighLimit).getIssuer();
}

// The limit stored in the field of the entry, unseated when the entry is
// absent or does not carry it.
std::optional<STObject>
limitOn(SLE::const_pointer const& sle, SField const& field)
{
    if (!sle || !sle->isFieldPresent(field))
        return std::nullopt;
    return sle->getFieldObject(field);
}

// The DestinationLimits of a WithdrawPreauth entry, unseated when the entry is
// absent or has none.
std::optional<STArray>
destinationLimitsOn(SLE::const_pointer const& sle)
{
    if (!sle || !sle->isFieldPresent(sfDestinationLimits))
        return std::nullopt;
    return sle->getFieldArray(sfDestinationLimits);
}

std::optional<STArray>
destinationLimitsOn(SLE const& sle)
{
    if (!sle.isFieldPresent(sfDestinationLimits))
        return std::nullopt;
    return sle.getFieldArray(sfDestinationLimits);
}

// Whether a DestinationLimits array holds one to the most limits, each in a
// different asset.
bool
isWellFormed(STArray const& limits)
{
    if (limits.empty() || limits.size() > kFirewallDestinationLimitsMax)
        return false;
    for (std::size_t i = 0; i < limits.size(); ++i)
    {
        auto const index =
            firewallDestinationLimit(limits, limits[i].getFieldAmount(sfLimitAmount).asset());
        if (index != i)
            return false;
    }
    return true;
}

// Whether `after` is `before` with only Spent and StartDate changed.
bool
isChargeOf(STArray const& before, STArray const& after)
{
    if (before.size() != after.size())
        return false;
    for (std::size_t i = 0; i < before.size(); ++i)
    {
        if (before[i].getFieldAmount(sfLimitAmount) != after[i].getFieldAmount(sfLimitAmount) ||
            before[i].getFieldU32(sfPeriod) != after[i].getFieldU32(sfPeriod))
            return false;
    }
    return true;
}

// Whether a FirewallLimitSet or WithdrawPreauth that sets the limit in
// `setAsset` changed only that limit: a new one has Spent 0, an updated one
// keeps the effective Spent and StartDate of its before value, and every other
// limit is as it was.
bool
checkSetLimits(
    std::optional<STArray> const& before,
    std::optional<STArray> const& after,
    Asset const& setAsset,
    NetClock::time_point now)
{
    if (before)
    {
        for (auto const& limit : *before)
        {
            Asset const asset = limit.getFieldAmount(sfLimitAmount).asset();
            if (asset != setAsset && (!after || !firewallDestinationLimit(*after, asset)))
                return false;
        }
    }
    if (!after)
        return true;

    for (auto const& limit : *after)
    {
        Asset const asset = limit.getFieldAmount(sfLimitAmount).asset();
        auto const index = before ? firewallDestinationLimit(*before, asset) : std::nullopt;
        if (asset != setAsset)
        {
            if (!index || limit != (*before)[*index])
                return false;
            continue;
        }
        if (!index)
        {
            if (limit.getFieldAmount(sfSpent) != beast::kZero)
                return false;
            continue;
        }
        auto const period = firewallLimitPeriod((*before)[*index], now);
        if (limit.getFieldAmount(sfSpent) != period.spent ||
            limit.getFieldU32(sfStartDate) != period.startDate)
            return false;
    }
    return true;
}

// The WithdrawPreauth entry a FirewallLimitSet with a Destination, or a
// WithdrawPreauth that authorizes, names, and the asset of the limit it sets.
std::optional<std::pair<uint256, Asset>>
namedLimit(STTx const& tx, AccountID const& sender)
{
    std::uint32_t const tag = tx[~sfDestinationTag].value_or(0);
    if (tx.getTxnType() == ttFIREWALL_LIMIT_SET && tx.isFieldPresent(sfDestination))
    {
        return std::pair{
            keylet::withdrawPreauth(sender, tx.getAccountID(sfDestination), tag).key,
            Asset{tx[sfAsset]}};
    }
    if (tx.getTxnType() == ttWITHDRAW_PREAUTH && tx.isFieldPresent(sfAuthorize) &&
        tx.isFieldPresent(sfLimitAmount))
    {
        return std::pair{
            keylet::withdrawPreauth(sender, tx.getAccountID(sfAuthorize), tag).key,
            tx[sfLimitAmount].asset()};
    }
    return std::nullopt;
}

}  // namespace

void
ValidFirewallOutflow::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (isFirewallEntry((before ? before : after)->getType()))
        entries_.emplace_back(before, isDelete ? nullptr : after);
}

bool
ValidFirewallOutflow::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const fee,
    ReadView const& view,
    beast::Journal const& j)
{
    if (!view.rules().enabled(featureFirewallLimits))
        return true;

    if (!checkLimitFields(tx, result, j) || !checkDestinationLimitFields(tx, result, view, j))
        return false;

    if (!isTesSuccess(result) || !tx.isFieldPresent(sfAccount))
        return true;

    AccountID const owner = tx.getAccountID(sfAccount);
    auto const sleFirewall = view.read(keylet::firewall(owner));
    if (!sleFirewall)
        return true;

    if (tx.getTxnType() == ttFIREWALL_LIMIT_SET)
        return checkLimitSet(view, owner, j);

    // A routed transaction to a preauthorized destination is charged to that
    // destination's limits and never to the account's.
    auto const route = firewallRoute(view, tx);
    if (route)
    {
        auto const key = keylet::withdrawPreauth(owner, route->destination, route->tag).key;
        auto const modified = std::ranges::find_if(entries_, [&key](auto const& entry) {
            auto const& [before, after] = entry;
            return (before ? before : after)->key() == key;
        });
        SLE::const_pointer const before =
            modified == entries_.end() ? view.read(keylet::withdrawPreauth(key)) : modified->first;
        SLE::const_pointer const after = modified == entries_.end() ? before : modified->second;
        if (before)
        {
            if (!checkNoAccountLimitChange(j))
                return false;
            return checkDestinationCharges(tx, fee, view, *before, after, j);
        }
    }
    return checkCharges(tx, fee, view, *sleFirewall, route.has_value(), j);
}

bool
ValidFirewallOutflow::checkNoAccountLimitChange(beast::Journal const& j) const
{
    for (auto const& [before, after] : entries_)
    {
        SLE const& sle = before ? *before : *after;
        for (SField const* field : limitFieldsOf(sle.getType()))
        {
            if (limitOn(before, *field) != limitOn(after, *field))
            {
                JLOG(j.fatal()) << "Invariant failed: a transaction to a preauthorized "
                                   "destination changed an account limit";
                return false;
            }
        }
    }
    return true;
}

bool
ValidFirewallOutflow::checkDestinationLimitFields(
    STTx const& tx,
    TER const result,
    ReadView const& view,
    beast::Journal const& j) const
{
    auto const type = tx.getTxnType();
    bool const setsLimits = type == ttFIREWALL_LIMIT_SET || type == ttWITHDRAW_PREAUTH;
    std::optional<AccountID> const sender = isTesSuccess(result) && tx.isFieldPresent(sfAccount)
        ? std::optional<AccountID>{tx.getAccountID(sfAccount)}
        : std::nullopt;
    auto const now = view.parentCloseTime();
    auto const route = firewallRoute(view, tx);
    std::optional<uint256> const chargedKey = route && sender
        ? std::optional<uint256>{keylet::withdrawPreauth(*sender, route->destination, route->tag)
                                     .key}
        : std::nullopt;

    for (auto const& [before, after] : entries_)
    {
        SLE const& sle = before ? *before : *after;
        if (sle.getType() != ltWITHDRAW_PREAUTH)
            continue;

        auto const limitsBefore = destinationLimitsOn(before);
        auto const limitsAfter = destinationLimitsOn(after);
        if (limitsAfter && !isWellFormed(*limitsAfter))
        {
            JLOG(j.fatal()) << "Invariant failed: a destination's limits are empty, too many "
                               "or not one per asset";
            return false;
        }
        if (limitsBefore == limitsAfter)
            continue;

        if (sender != sle.getAccountID(sfAccount))
        {
            JLOG(j.fatal()) << "Invariant failed: a destination's limits changed other than by a "
                               "successful transaction of their owner";
            return false;
        }

        // Removing the preauthorization removes its limits.
        if (!after)
        {
            if (type != ttWITHDRAW_PREAUTH && type != ttFIREWALL_DELETE)
            {
                JLOG(j.fatal()) << "Invariant failed: a preauthorization with limits was deleted "
                                   "other than by WithdrawPreauth or FirewallDelete";
                return false;
            }
            continue;
        }

        if (setsLimits)
        {
            // Only the entry the transaction names changes, and only in the
            // asset it sets.
            auto const named = namedLimit(tx, *sender);
            if (!named || named->first != sle.key() ||
                !checkSetLimits(limitsBefore, limitsAfter, named->second, now))
            {
                JLOG(j.fatal()) << "Invariant failed: a destination limit was set with a wrong "
                                   "spent";
                return false;
            }
            continue;
        }

        // A charge, by a routed transaction to this preauthorization, changes
        // only Spent and StartDate.
        if (chargedKey != sle.key() || !limitsBefore || !limitsAfter ||
            !isChargeOf(*limitsBefore, *limitsAfter))
        {
            JLOG(j.fatal()) << "Invariant failed: a destination's limits changed other than by "
                               "a charge";
            return false;
        }
    }
    return true;
}

bool
ValidFirewallOutflow::checkDestinationCharges(
    STTx const& tx,
    XRPAmount fee,
    ReadView const& view,
    SLE const& preauthBefore,
    SLE::const_pointer const& preauthAfter,
    beast::Journal const& j) const
{
    auto const limitsBefore = destinationLimitsOn(preauthBefore);
    auto const limitsAfter = destinationLimitsOn(preauthAfter);
    if (!limitsBefore)
    {
        if (limitsAfter)
        {
            JLOG(j.fatal()) << "Invariant failed: a destination with no limits gained one";
            return false;
        }
        return true;
    }

    AccountID const owner = tx.getAccountID(sfAccount);
    auto const now = view.parentCloseTime();
    auto const charged = firewallChargedAssets(entries_, tx, owner);

    // A limit in an asset the transaction does not charge stays as it was.
    for (auto const& limit : *limitsBefore)
    {
        Asset const asset = limit.getFieldAmount(sfLimitAmount).asset();
        if (std::ranges::find(charged, asset) != charged.end())
            continue;
        auto const index =
            limitsAfter ? firewallDestinationLimit(*limitsAfter, asset) : std::nullopt;
        if (!index || (*limitsAfter)[*index] != limit)
        {
            JLOG(j.fatal()) << "Invariant failed: a destination limit changed that the "
                               "transaction does not charge";
            return false;
        }
    }

    for (auto const& asset : charged)
    {
        Number const charge = firewallRouteCharge(entries_, tx, owner, asset, fee);
        auto const index = firewallDestinationLimit(*limitsBefore, asset);
        if (!index)
        {
            if (charge > Number{})
            {
                JLOG(j.fatal()) << "Invariant failed: an asset left for a destination that has no "
                                   "limit in it";
                return false;
            }
            continue;
        }

        STObject const& limit = (*limitsBefore)[*index];
        auto const period = firewallLimitPeriod(limit, now);
        Number const spent = Number(period.spent) + charge;
        if (charge > Number{} && spent > Number(limit.getFieldAmount(sfLimitAmount)))
        {
            JLOG(j.fatal()) << "Invariant failed: an outflow exceeded a destination's limit";
            return false;
        }

        auto const indexAfter =
            limitsAfter ? firewallDestinationLimit(*limitsAfter, asset) : std::nullopt;
        if (!indexAfter ||
            (*limitsAfter)[*indexAfter].getFieldAmount(sfSpent) != STAmount{asset, spent} ||
            (*limitsAfter)[*indexAfter].getFieldU32(sfStartDate) != period.startDate)
        {
            JLOG(j.fatal()) << "Invariant failed: a destination limit's spent does not match its "
                               "charge";
            return false;
        }
    }
    return true;
}

bool
ValidFirewallOutflow::checkLimitFields(STTx const& tx, TER const result, beast::Journal const& j)
    const
{
    bool const isLimitSet = tx.getTxnType() == ttFIREWALL_LIMIT_SET;
    bool const isLimitDelete = isLimitSet && tx.isFlag(tfLimitDelete);
    std::optional<AccountID> const sender = isTesSuccess(result) && tx.isFieldPresent(sfAccount)
        ? std::optional<AccountID>{tx.getAccountID(sfAccount)}
        : std::nullopt;

    for (auto const& [before, after] : entries_)
    {
        SLE const& sle = before ? *before : *after;
        for (SField const* field : limitFieldsOf(sle.getType()))
        {
            auto const limitBefore = limitOn(before, *field);
            auto const limitAfter = limitOn(after, *field);
            if (limitBefore == limitAfter)
                continue;

            bool const byOwner = sender == limitOwner(sle, *field);
            if (!limitBefore && (!byOwner || !isLimitSet || isLimitDelete))
            {
                JLOG(j.fatal()) << "Invariant failed: a firewall limit was added other than by "
                                   "its owner's FirewallLimitSet";
                return false;
            }
            if (!limitAfter && (!byOwner || !isLimitDelete))
            {
                JLOG(j.fatal()) << "Invariant failed: a firewall limit was removed other than by "
                                   "its owner's FirewallLimitSet";
                return false;
            }
            if (!byOwner)
            {
                JLOG(j.fatal()) << "Invariant failed: a firewall limit changed other than by a "
                                   "successful transaction of its owner";
                return false;
            }
        }
    }

    return true;
}

bool
ValidFirewallOutflow::checkLimitSet(
    ReadView const& view,
    AccountID const& owner,
    beast::Journal const& j) const
{
    auto const now = view.parentCloseTime();
    std::int64_t limitDelta = 0;
    std::int64_t countDelta = 0;

    for (auto const& [before, after] : entries_)
    {
        SLE const& sle = before ? *before : *after;
        if (sle.getType() == ltFIREWALL)
        {
            auto const count = [](SLE::const_pointer const& firewall) {
                return firewall ? std::int64_t{(*firewall)[~sfLimitCount].value_or(0)} : 0;
            };
            if (sle.getAccountID(sfOwner) == owner)
                countDelta = count(after) - count(before);
            continue;
        }

        for (SField const* field : limitFieldsOf(sle.getType()))
        {
            auto const limitBefore = limitOn(before, *field);
            auto const limitAfter = limitOn(after, *field);
            if (!limitBefore && limitAfter)
            {
                ++limitDelta;
                if (limitAfter->getFieldAmount(sfSpent) != beast::kZero)
                {
                    JLOG(j.fatal()) << "Invariant failed: a created firewall limit has spent";
                    return false;
                }
            }
            else if (limitBefore && !limitAfter)
            {
                --limitDelta;
            }
            else if (limitBefore && limitAfter && *limitBefore != *limitAfter)
            {
                auto const period = firewallLimitPeriod(*limitBefore, now);
                if (limitAfter->getFieldAmount(sfSpent) != period.spent ||
                    limitAfter->getFieldU32(sfStartDate) != period.startDate)
                {
                    JLOG(j.fatal()) << "Invariant failed: a firewall limit update changed what "
                                       "was spent";
                    return false;
                }
            }
        }
    }

    if (limitDelta != countDelta)
    {
        JLOG(j.fatal()) << "Invariant failed: a firewall's limit count does not match its limits";
        return false;
    }

    return true;
}

bool
ValidFirewallOutflow::checkCharges(
    STTx const& tx,
    XRPAmount fee,
    ReadView const& view,
    SLE const& firewall,
    bool routed,
    beast::Journal const& j) const
{
    AccountID const owner = tx.getAccountID(sfAccount);
    AccountID const backup = firewall.getAccountID(sfBackup);
    bool const refusesUnlisted = firewall[~sfUnlistedAssets].value_or(0) == 1;
    auto const now = view.parentCloseTime();

    for (auto const& asset : firewallChargedAssets(entries_, tx, owner))
    {
        // A routed transaction here has no preauthorized destination, so its
        // destination is not the backup's preauthorization.
        Number const charge = routed ? firewallRouteCharge(entries_, tx, owner, asset, fee)
                                     : firewallCharge(entries_, tx, owner, backup, asset, fee);
        auto const location = firewallLimitField(owner, asset);
        std::optional<STObject> limitBefore;
        std::optional<STObject> limitAfter;
        if (location)
        {
            auto const modified = std::ranges::find_if(entries_, [&](auto const& entry) {
                auto const& [before, after] = entry;
                return (before ? before : after)->key() == location->entry.key;
            });
            SLE::const_pointer const before =
                modified == entries_.end() ? view.read(location->entry) : modified->first;
            SLE::const_pointer const after = modified == entries_.end() ? before : modified->second;
            limitBefore = limitOn(before, *location->field);
            limitAfter = limitOn(after, *location->field);
        }

        if (!limitBefore)
        {
            if ((refusesUnlisted || routed) && charge > Number{})
            {
                JLOG(j.fatal()) << "Invariant failed: an asset with no firewall limit left an "
                                   "account that refuses unlisted assets";
                return false;
            }
            continue;
        }

        auto const period = firewallLimitPeriod(*limitBefore, now);
        Number const spent = Number(period.spent) + charge;
        if (charge > Number{} && spent > Number(limitBefore->getFieldAmount(sfLimitAmount)))
        {
            JLOG(j.fatal()) << "Invariant failed: an outflow exceeded a firewall limit";
            return false;
        }

        if (!limitAfter || limitAfter->getFieldAmount(sfSpent) != STAmount{asset, spent})
        {
            JLOG(j.fatal()) << "Invariant failed: a firewall limit's spent does not "
                               "match its charge";
            return false;
        }
    }

    return true;
}

}  // namespace xrpl
