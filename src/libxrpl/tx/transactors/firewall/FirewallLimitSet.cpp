#include <xrpl/tx/transactors/firewall/FirewallLimitSet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/FirewallLimitHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace xrpl {

namespace {

// Whether the change widens what can leave the account, which needs the
// counterparty's signature.
bool
isLoosening(STTx const& tx, SLE const& firewall, std::optional<STObject> const& limit)
{
    bool const refusesUnlisted = firewall[~sfUnlistedAssets].value_or(0) == 1;

    // A new limit above zero is also an allowance that may go to a destination
    // with no preauthorization, so it loosens whatever UnlistedAssets is.
    if (!limit)
        return refusesUnlisted || tx[sfLimitAmount].signum() > 0;

    if (tx.isFlag(tfLimitDelete))
        return !refusesUnlisted;

    return tx[sfLimitAmount] > (*limit)[sfLimitAmount] || tx[sfPeriod] < (*limit)[sfPeriod];
}

// Whether a change to a destination's limits widens what can leave the
// account. An entry with no limits is unbounded and one with limits refuses
// every asset it does not list, so adding an asset to a limited entry and
// removing its last limit both loosen.
bool
isDestinationLoosening(STTx const& tx, STArray const* limits, std::optional<std::size_t> index)
{
    if (!limits)
        return false;
    if (!index)
        return true;
    if (tx.isFlag(tfLimitDelete))
        return limits->size() == 1;
    STObject const& limit = (*limits)[*index];
    return tx[sfLimitAmount] > limit[sfLimitAmount] || tx[sfPeriod] < limit[sfPeriod];
}

// Whether the account issues the asset.
bool
isIssuedBy(Asset const& asset, AccountID const& account)
{
    if (asset.native())
        return false;
    return asset.visit(
        [&account](Issue const& issue) { return issue.account == account; },
        [&account](MPTIssue const& issue) { return issue.getIssuer() == account; });
}

}  // namespace

bool
FirewallLimitSet::checkExtraFeatures(PreflightContext const& ctx)
{
    return ctx.rules.enabled(featureFirewall);
}

std::uint32_t
FirewallLimitSet::getFlagsMask(PreflightContext const& ctx)
{
    return tfFirewallLimitSetMask;
}

XRPAmount
FirewallLimitSet::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    return Transactor::calculateBaseFee(view, tx) + calculateCounterpartyFee(view, tx);
}

NotTEC
FirewallLimitSet::preflight(PreflightContext const& ctx)
{
    // The counterparty's consent is its signature, which an inner Batch
    // transaction cannot carry.
    if (ctx.tx.isFlag(tfInnerBatchTxn))
        return temINVALID_INNER_BATCH;

    bool const hasDestination = ctx.tx.isFieldPresent(sfDestination);
    if (ctx.tx.isFieldPresent(sfDestinationTag) && !hasDestination)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: DestinationTag needs a Destination";
        return temMALFORMED;
    }

    // A destination's limit sits on its WithdrawPreauth entry, not on a
    // holding, so it may be in an IOU the account issues. An MPT issuer holds no
    // MPToken, so its outflow of its own MPT cannot be charged to any limit.
    Asset const asset = ctx.tx[sfAsset];
    bool const ownAsset = isIssuedBy(asset, ctx.tx.getAccountID(sfAccount));
    if (ownAsset && (!hasDestination || asset.holds<MPTIssue>()))
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: an asset the account issues has no limit";
        return temBAD_ISSUER;
    }

    bool const hasAmount = ctx.tx.isFieldPresent(sfLimitAmount);
    bool const hasPeriod = ctx.tx.isFieldPresent(sfPeriod);
    if (ctx.tx.isFlag(tfLimitDelete))
    {
        if (hasAmount || hasPeriod)
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: a delete carries no LimitAmount or Period";
            return temMALFORMED;
        }
    }
    else
    {
        if (!hasAmount || !hasPeriod)
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: LimitAmount and Period are required";
            return temMALFORMED;
        }

        STAmount const amount = ctx.tx[sfLimitAmount];
        if (amount.asset() != ctx.tx[sfAsset] || amount.negative() || !isLegalNet(amount) ||
            !isLegalMPT(amount))
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: LimitAmount is invalid";
            return temBAD_AMOUNT;
        }

        std::uint32_t const period = ctx.tx[sfPeriod];
        if (period < kFirewallLimitMinPeriod || period > kFirewallLimitMaxPeriod)
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: Period is out of range";
            return temMALFORMED;
        }
    }

    if (ctx.tx.isFieldPresent(sfCounterpartySignature))
    {
        if (auto const ret = detail::preflightCheckSigningKey(
                ctx.tx.getFieldObject(sfCounterpartySignature), ctx.j))
            return ret;
    }

    return tesSUCCESS;
}

TER
FirewallLimitSet::preclaimDestination(PreclaimContext const& ctx, SLE const& firewall)
{
    AccountID const account = ctx.tx.getAccountID(sfAccount);
    AccountID const destination = ctx.tx.getAccountID(sfDestination);
    std::uint32_t const tag = ctx.tx[~sfDestinationTag].value_or(0);
    auto const slePreauth = ctx.view.read(keylet::withdrawPreauth(account, destination, tag));
    if (!slePreauth)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the destination is not preauthorized";
        return tecNO_ENTRY;
    }

    // The sweep to the backup stays unbounded.
    if (isFirewallBackupEntry(firewall, destination, tag))
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the backup takes no limit";
        return tecNO_PERMISSION;
    }

    STArray const* const limits = slePreauth->isFieldPresent(sfDestinationLimits)
        ? &slePreauth->getFieldArray(sfDestinationLimits)
        : nullptr;
    auto const index = limits ? firewallDestinationLimit(*limits, ctx.tx[sfAsset]) : std::nullopt;
    if (ctx.tx.isFlag(tfLimitDelete) && !index)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the limit to delete does not exist";
        return tecNO_ENTRY;
    }
    if (!ctx.tx.isFlag(tfLimitDelete) && !index && limits &&
        limits->size() >= kFirewallDestinationLimitsMax)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the destination has the most limits";
        return tecARRAY_TOO_LARGE;
    }

    if (!ctx.tx.isFieldPresent(sfCounterpartySignature))
    {
        if (isDestinationLoosening(ctx.tx, limits, index))
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: a loosening needs the counterparty's "
                                   "signature";
            return temBAD_SIGNER;
        }
        return tesSUCCESS;
    }
    return Transactor::checkSign(
        ctx.view,
        ctx.flags,
        ctx.parentBatchId,
        firewall.getAccountID(sfCounterparty),
        ctx.tx.getFieldObject(sfCounterpartySignature),
        ctx.j);
}

TER
FirewallLimitSet::preclaim(PreclaimContext const& ctx)
{
    AccountID const account = ctx.tx.getAccountID(sfAccount);
    auto const sleFirewall = ctx.view.read(keylet::firewall(account));
    if (!sleFirewall)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the account has no firewall";
        return tecNO_TARGET;
    }

    if (ctx.tx.isFieldPresent(sfDestination))
        return preclaimDestination(ctx, *sleFirewall);

    Asset const asset = ctx.tx[sfAsset];
    auto const location = firewallLimitField(account, asset);
    if (!location)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    auto const sleHolding = ctx.view.read(location->entry);
    if (asset.holds<Issue>() && !asset.native())
    {
        // The owner's side of the line holds nothing without its reserve flag.
        bool const ownerIsLow = location->field == &sfLowFirewallLimit;
        if (!sleHolding || !sleHolding->isFlag(ownerIsLow ? lsfLowReserve : lsfHighReserve))
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: the account holds no line of the asset";
            return tecNO_LINE;
        }

        // A limit on a line to a pseudo-account would keep its AMM, Vault or
        // LoanBroker from being deleted.
        auto const sleIssuer = ctx.view.read(keylet::account(asset.get<Issue>().account));
        if (sleIssuer && isPseudoAccount(sleIssuer))
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: a pseudo-account's line takes no limit";
            return tecNO_PERMISSION;
        }
    }
    else if (!sleHolding)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the account holds none of the asset";
        return tecOBJECT_NOT_FOUND;
    }

    std::optional<STObject> limit;
    if (sleHolding->isFieldPresent(*location->field))
        limit = sleHolding->getFieldObject(*location->field);

    if (ctx.tx.isFlag(tfLimitDelete) && !limit)
    {
        JLOG(ctx.j.trace()) << "FirewallLimitSet: the limit to delete does not exist";
        return tecNO_ENTRY;
    }

    if (!ctx.tx.isFieldPresent(sfCounterpartySignature))
    {
        if (isLoosening(ctx.tx, *sleFirewall, limit))
        {
            JLOG(ctx.j.trace()) << "FirewallLimitSet: a loosening needs the counterparty's "
                                   "signature";
            return temBAD_SIGNER;
        }
        return tesSUCCESS;
    }

    return Transactor::checkSign(
        ctx.view,
        ctx.flags,
        ctx.parentBatchId,
        sleFirewall->getAccountID(sfCounterparty),
        ctx.tx.getFieldObject(sfCounterpartySignature),
        ctx.j);
}

TER
FirewallLimitSet::applyDestination()
{
    AccountID const destination = ctx_.tx.getAccountID(sfDestination);
    std::uint32_t const tag = ctx_.tx[~sfDestinationTag].value_or(0);
    auto const slePreauth = view().peek(keylet::withdrawPreauth(accountID_, destination, tag));
    if (!slePreauth)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    Asset const asset = ctx_.tx[sfAsset];
    STArray limits = slePreauth->isFieldPresent(sfDestinationLimits)
        ? slePreauth->getFieldArray(sfDestinationLimits)
        : STArray{sfDestinationLimits};
    auto const index = firewallDestinationLimit(limits, asset);
    auto const now = view().parentCloseTime();

    if (ctx_.tx.isFlag(tfLimitDelete))
    {
        if (!index)
            return tefINTERNAL;  // LCOV_EXCL_LINE
        limits.erase(limits.begin() + static_cast<std::ptrdiff_t>(*index));
    }
    else if (index)
    {
        // What was spent in the current period is kept across a change.
        STObject& limit = limits[*index];
        auto const period = firewallLimitPeriod(limit, now);
        limit.setFieldAmount(sfSpent, period.spent);
        limit.setFieldU32(sfStartDate, period.startDate);
        limit.setFieldAmount(sfLimitAmount, ctx_.tx[sfLimitAmount]);
        limit.setFieldU32(sfPeriod, ctx_.tx[sfPeriod]);
    }
    else
    {
        STObject limit = STObject::makeInnerObject(sfFirewallLimit);
        limit.setFieldAmount(sfLimitAmount, ctx_.tx[sfLimitAmount]);
        limit.setFieldU32(sfPeriod, ctx_.tx[sfPeriod]);
        limit.setFieldAmount(sfSpent, STAmount{asset});
        limit.setFieldU32(sfStartDate, now.time_since_epoch().count());
        limits.push_back(std::move(limit));
    }

    // An empty array is stored as absent.
    if (limits.empty())
    {
        slePreauth->makeFieldAbsent(sfDestinationLimits);
    }
    else
    {
        slePreauth->setFieldArray(sfDestinationLimits, std::move(limits));
    }
    view().update(slePreauth);
    return tesSUCCESS;
}

TER
FirewallLimitSet::doApply()
{
    if (ctx_.tx.isFieldPresent(sfDestination))
        return applyDestination();

    auto const location = firewallLimitField(accountID_, ctx_.tx[sfAsset]);
    if (!location)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    auto const sleHolding = view().peek(location->entry);
    auto const sleFirewall = view().peek(keylet::firewall(accountID_));
    if (!sleHolding || !sleFirewall)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    SField const& field = *location->field;
    std::uint32_t const limitCount = (*sleFirewall)[~sfLimitCount].valueOr(0);

    if (ctx_.tx.isFlag(tfLimitDelete))
    {
        if (!sleHolding->isFieldPresent(field))
            return tefINTERNAL;  // LCOV_EXCL_LINE

        sleHolding->makeFieldAbsent(field);
        view().update(sleHolding);

        // A count of zero is stored as absent.
        if (limitCount <= 1)
        {
            sleFirewall->makeFieldAbsent(sfLimitCount);
        }
        else
        {
            sleFirewall->setFieldU32(sfLimitCount, limitCount - 1);
        }
        view().update(sleFirewall);
        return tesSUCCESS;
    }

    auto const now = view().parentCloseTime();

    if (sleHolding->isFieldPresent(field))
    {
        // What was spent in the current period is kept across a change.
        STObject& limit = sleHolding->peekFieldObject(field);
        auto const period = firewallLimitPeriod(limit, now);
        limit.setFieldAmount(sfSpent, period.spent);
        limit.setFieldU32(sfStartDate, period.startDate);
        limit.setFieldAmount(sfLimitAmount, ctx_.tx[sfLimitAmount]);
        limit.setFieldU32(sfPeriod, ctx_.tx[sfPeriod]);
        view().update(sleHolding);
        return tesSUCCESS;
    }

    STObject limit = STObject::makeInnerObject(field);
    limit.setFieldAmount(sfLimitAmount, ctx_.tx[sfLimitAmount]);
    limit.setFieldU32(sfPeriod, ctx_.tx[sfPeriod]);
    limit.setFieldAmount(sfSpent, STAmount{ctx_.tx[sfAsset]});
    limit.setFieldU32(sfStartDate, now.time_since_epoch().count());
    sleHolding->setFieldObject(field, limit);
    view().update(sleHolding);

    sleFirewall->setFieldU32(sfLimitCount, limitCount + 1);
    view().update(sleFirewall);
    return tesSUCCESS;
}

void
FirewallLimitSet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
}

bool
FirewallLimitSet::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
