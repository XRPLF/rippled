#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace xrpl {

/**
 * @brief Invariants: Loan brokers are internally consistent
 *
 * 1. If `LoanBroker.OwnerCount = 0` the `DirectoryNode` will have at most one
 *    node (the root), which will only hold entries for `RippleState` or
 *    `MPToken` objects: one for the vault asset and, when `sfCollateralAsset`
 *    is another asset, one for the collateral.
 * 2. Under featureLendingProtocolV1_1, an `ltLOAN_BROKER` may only be deleted
 *    by a `ttLOAN_BROKER_DELETE` transaction, and only when its pre-state
 *    `OwnerCount` is zero and its pre-state `DebtTotal` rounds to zero at the
 *    vault's `AssetsTotal` scale, as `LoanBrokerDelete::preclaim` requires.
 * 3. At most one `ltLOAN_BROKER` may be deleted in a single transaction.
 * 4. For a LoanBroker with `sfCollateralAsset`, outside `ttLOAN_BROKER_DELETE`:
 *    the change in its pseudo-account's balance of that asset is never less
 *    than the change in `sfCollateralAmount` of its Loans, plus the change in
 *    `sfCoverAvailable` when the collateral is the vault asset, and exceeds it
 *    for an IOU by less than one unit at the exponent of the largest balance
 *    the transaction can reach for each of those fields that changed, and not
 *    at all for XRP and MPT; and for collateral in the vault asset,
 *    `sfCoverAvailable` is at most that balance.
 * 5. A `ttLOAN_PAY` with `tfLoanLiquidate` gives the liquidator at most
 *    `repay × (1 + sfLiquidationBonus) / priceHigh` of collateral, `repay`
 *    being what the liquidator paid in the vault asset.
 *
 */
class ValidLoanBroker
{
    // Not all of these elements will necessarily be populated. Remaining items
    // will be looked up as needed.
    struct BrokerInfo
    {
        SLE::const_pointer brokerBefore = nullptr;
        // After is used for most of the checks, except
        // those that check changed values.
        SLE::const_pointer brokerAfter = nullptr;
    };
    // Collect all the LoanBrokers found directly or indirectly through
    // pseudo-accounts. Key is the brokerID / index. It will be used to find the
    // LoanBroker object if brokerBefore and brokerAfter are nullptr
    std::map<UInt256, BrokerInfo> brokers_;
    // The broker whose ledger entry was deleted by this transaction, if any.
    // Only ttLOAN_BROKER_DELETE removes a broker, and it removes exactly one.
    // This is the pre-transaction state, which is what LoanBrokerDelete::preclaim
    // reads when it decides whether the broker may be deleted, so the deletion invariants inspect
    // the same DebtTotal and OwnerCount that the transactor did.
    SLE::const_pointer deletedBroker_ = nullptr;
    // Set if visitEntry observes more than one ltLOAN_BROKER deletion in the
    // same transaction. Enforced as its own invariant in finalize.
    bool multipleBrokerDeletions_ = false;
    // Collect all the modified trust lines. Their high and low accounts will be
    // loaded to look for LoanBroker pseudo-accounts.
    std::vector<SLE::const_pointer> lines_;
    // Collect all the modified MPTokens. Their accounts will be loaded to look
    // for LoanBroker pseudo-accounts.
    std::vector<SLE::const_pointer> mpts_;

    // The change in a balance, with the largest exponent of the trust line
    // balances it was computed from.
    struct BalanceDelta
    {
        Number delta = Number{};
        int exponent = 0;
    };
    // The change in the balance of every modified AccountRoot, RippleState and
    // MPToken, keyed by ledger entry.
    std::map<uint256, BalanceDelta> balanceDeltas_;
    // How the sfCollateralAmount of a LoanBroker's modified Loans changed.
    struct CollateralChange
    {
        // The sum of the changes.
        Number delta = Number{};
        // The sum of the falls.
        Number falls = Number{};
        // The number of Loans whose sfCollateralAmount changed.
        std::int64_t changed = 0;
    };
    // The collateral changes of the modified Loans of each LoanBroker, keyed by
    // LoanBroker.
    std::map<uint256, CollateralChange> collateralChanges_;

    /**
     * The change in what account holds of asset, from the entries this
     * transaction modified.
     *
     * @return The change, in the account's terms; std::nullopt when the entry
     *     holding it was not modified.
     */
    [[nodiscard]] std::optional<BalanceDelta>
    holdingDelta(AccountID const& account, Asset const& asset) const;

    /**
     * Invariant 4's allowance on pseudo's holding of asset: for an IOU, one
     * unit at the exponent of the largest balance the holding reaches in the
     * transaction for each field in records that changed; zero for XRP and MPT.
     *
     * @param lineDelta The holding's change.
     * @param records The changes of the fields the holding backs.
     */
    [[nodiscard]] static Number
    lineRoundingAllowance(
        ReadView const& view,
        AccountID const& pseudo,
        Asset const& asset,
        Number const& lineDelta,
        CollateralChange const& records);

    /**
     * Check invariant 5 for a `ttLOAN_PAY` with `tfLoanLiquidate`; any other
     * transaction passes.
     */
    [[nodiscard]] bool
    finalizeLiquidation(
        STTx const& tx,
        XRPAmount fee,
        ReadView const& view,
        beast::Journal const& j) const;

    static bool
    goodZeroDirectory(
        ReadView const& view,
        SLE::ConstRef dir,
        std::size_t maxHoldings,
        beast::Journal const& j);

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

}  // namespace xrpl
