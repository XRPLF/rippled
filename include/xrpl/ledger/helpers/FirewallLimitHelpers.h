#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl {

/**
 * The shortest period a firewall limit may have, in seconds.
 */
inline constexpr std::uint32_t kFirewallLimitMinPeriod = 60;

/**
 * The longest period a firewall limit may have, in seconds: 365 days.
 */
inline constexpr std::uint32_t kFirewallLimitMaxPeriod = 31'536'000;

/**
 * The most limits a WithdrawPreauth entry may hold in DestinationLimits.
 */
inline constexpr std::size_t kFirewallDestinationLimitsMax = 8;

/**
 * A firewall limit's Spent and StartDate brought to a given time.
 */
struct FirewallLimitPeriod
{
    STAmount spent;
    std::uint32_t startDate = 0;
};

/**
 * The effective Spent and StartDate of a firewall limit at `now`.
 *
 * When the stored period has ended, Spent is zero and StartDate advances by
 * whole periods; otherwise both are the stored values.
 */
[[nodiscard]] FirewallLimitPeriod
firewallLimitPeriod(STObject const& limit, NetClock::time_point now);

/**
 * Where a firewall limit is stored: the ledger entry that holds the limited
 * balance, and the inner-object field on it.
 */
struct FirewallLimitField
{
    Keylet entry;
    SField const* field;
};

/**
 * Where the owner's limit on `asset` is stored: XRP on the owner's
 * AccountRoot, an IOU on the owner's side of its RippleState, an MPT on the
 * owner's MPToken. Unseated for an IOU or MPT the owner issues, which has no
 * limit.
 */
[[nodiscard]] std::optional<FirewallLimitField>
firewallLimitField(AccountID const& owner, Asset const& asset);

/**
 * The (before, after) entry pairs of a transaction that the firewall limits
 * read. `before` is unseated for a created entry and `after` for a deleted one.
 */
using FirewallEntries = std::vector<std::pair<SLE::const_pointer, SLE::const_pointer>>;

/**
 * Whether an entry of this type is kept in FirewallEntries.
 */
[[nodiscard]] bool
isFirewallEntry(LedgerEntryType type) noexcept;

/**
 * The most the transaction's own fields let leave the owner before it is
 * applied, or unseated when its bound is zero.
 */
[[nodiscard]] std::optional<STAmount>
firewallFieldBound(STTx const& tx);

/**
 * The destination of a routed transaction and its tag, which name the
 * WithdrawPreauth entry that decides where the transaction is charged.
 */
struct FirewallRoute
{
    AccountID destination;
    std::uint32_t tag = 0;
};

/**
 * Whether a transaction of this type is routed: a Payment, EscrowCreate,
 * PaymentChannelCreate, PaymentChannelFund or CheckCreate.
 */
[[nodiscard]] bool
isFirewallRoutedType(TxType type) noexcept;

/**
 * The route of a routed transaction: its Destination and DestinationTag, or
 * the channel's for a PaymentChannelFund. Unseated for a transaction that is
 * not routed, one without a Destination, or a PaymentChannelFund whose
 * channel is not in the view.
 */
[[nodiscard]] std::optional<FirewallRoute>
firewallRoute(ReadView const& view, STTx const& tx);

/**
 * Whether the WithdrawPreauth entry of (owner, destination, tag) is the
 * firewall's backup entry, which never holds a limit.
 */
[[nodiscard]] bool
isFirewallBackupEntry(SLE const& firewall, AccountID const& destination, std::uint32_t tag);

/**
 * The index of the limit in `asset` among a WithdrawPreauth entry's
 * DestinationLimits, or unseated when it has none in that asset.
 */
[[nodiscard]] std::optional<std::size_t>
firewallDestinationLimit(STArray const& limits, Asset const& asset);

/**
 * The value a CheckCreate or a buy NFTokenCreateOffer commits for a third
 * party to take later, or unseated for every other transaction.
 */
[[nodiscard]] std::optional<STAmount>
firewallCommitment(STTx const& tx);

/**
 * Every asset the owner's balances changed in, plus the asset of the
 * transaction's commitment.
 */
[[nodiscard]] std::vector<Asset>
firewallChargedAssets(FirewallEntries const& entries, STTx const& tx, AccountID const& owner);

/**
 * The owner's net decrease of `asset` over the entry pairs, excluding the fee
 * when the owner paid it.
 */
[[nodiscard]] Number
firewallOutflow(
    FirewallEntries const& entries,
    STTx const& tx,
    AccountID const& owner,
    Asset const& asset,
    XRPAmount fee);

/**
 * What a routed transaction is charged on `asset`: the outflow plus the
 * commitment, never below zero. It goes to one place, the destination's
 * limits or the account's.
 */
[[nodiscard]] Number
firewallRouteCharge(
    FirewallEntries const& entries,
    STTx const& tx,
    AccountID const& owner,
    Asset const& asset,
    XRPAmount fee);

/**
 * What the transaction is charged against the owner's limits on `asset`: the
 * outflow plus the commitment, less what the backup received, and never below
 * zero.
 */
[[nodiscard]] Number
firewallCharge(
    FirewallEntries const& entries,
    STTx const& tx,
    AccountID const& owner,
    AccountID const& backup,
    Asset const& asset,
    XRPAmount fee);

}  // namespace xrpl
