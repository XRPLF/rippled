#include <xrpl/tx/invariants/LoanBrokerInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace xrpl {

namespace {

// A balance and its trust-line exponent.
struct EntryBalance
{
    Number value;
    int exponent = 0;
};

// The drops of an AccountRoot, the low account's balance of a RippleState, or the amount of an
// MPToken; std::nullopt for any other entry.
std::optional<EntryBalance>
entryBalance(SLE const& sle)
{
    switch (sle.getType())
    {
        case ltACCOUNT_ROOT:
            return EntryBalance{.value = Number{sle.getFieldAmount(sfBalance)}};
        case ltRIPPLE_STATE: {
            STAmount const balance = sle.getFieldAmount(sfBalance);
            return EntryBalance{.value = Number{balance}, .exponent = balance.exponent()};
        }
        case ltMPTOKEN:
            return EntryBalance{
                .value = Number{static_cast<std::int64_t>(sle.getFieldU64(sfMPTAmount))}};
        default:
            return std::nullopt;
    }
}

// The sfCollateralAmount of a Loan; 0 when it has none.
Number
loanCollateral(SLE const& loan)
{
    std::optional<STAmount> const collateral = loan[~sfCollateralAmount];
    return collateral ? Number{*collateral} : Number{};
}

}  // namespace

void
ValidLoanBroker::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // Balance changes, and the collateral changes of each broker's secured Loans, for the
    // collateral checks of finalize. An erased entry holds nothing after.
    auto const was = before ? entryBalance(*before) : std::nullopt;
    auto const is = isDelete ? std::nullopt : entryBalance(*after);
    if (was || is)
    {
        auto& balance = balanceDeltas_[after->key()];
        balance.delta = (is ? is->value : Number{}) - (was ? was->value : Number{});
        balance.exponent =
            std::max(was ? was->exponent : is->exponent, is ? is->exponent : was->exponent);
    }
    if (after->getType() == ltLOAN &&
        ((before && before->isFieldPresent(sfCollateralAmount)) ||
         after->isFieldPresent(sfCollateralAmount)))
    {
        uint256 const brokerID = after->at(sfLoanBrokerID);
        Number const was = before ? loanCollateral(*before) : Number{};
        Number const is = isDelete ? Number{} : loanCollateral(*after);
        auto& change = collateralChanges_[brokerID];
        change.delta += is - was;
        if (is != was)
        {
            change.falls += std::max(was - is, Number{});
            ++change.changed;
        }
        brokers_.emplace(brokerID, BrokerInfo{});
    }

    // Track LoanBroker deletions so finalize() can enforce:
    //   (a) only ttLOAN_BROKER_DELETE removes a broker
    //   (b) at most one broker is removed per transaction
    //   (c) DebtTotal and OwnerCount were zero before deletion
    // `before` is the pre-transaction state, which is what
    // LoanBrokerDelete::preclaim reads. Erased trust lines and MPTokens need no
    // special handling here: the branches below already record them.
    if (isDelete && after->getType() == ltLOAN_BROKER)
    {
        if (deletedBroker_)
        {
            multipleBrokerDeletions_ = true;
        }
        else
        {
            deletedBroker_ = before;
        }
    }
    if (after->getType() == ltLOAN_BROKER)
    {
        auto& broker = brokers_[after->key()];
        broker.brokerBefore = before;
        broker.brokerAfter = after;
    }
    else if (after->getType() == ltACCOUNT_ROOT && after->isFieldPresent(sfLoanBrokerID))
    {
        auto const& loanBrokerID = after->at(sfLoanBrokerID);
        // create an entry if one doesn't already exist
        brokers_.emplace(loanBrokerID, BrokerInfo{});
    }
    else if (after->getType() == ltRIPPLE_STATE)
    {
        lines_.emplace_back(after);
    }
    else if (after->getType() == ltMPTOKEN)
    {
        mpts_.emplace_back(after);
    }
}

bool
ValidLoanBroker::goodZeroDirectory(
    ReadView const& view,
    SLE::ConstRef dir,
    std::size_t maxHoldings,
    beast::Journal const& j)
{
    auto const next = dir->at(~sfIndexNext);
    auto const prev = dir->at(~sfIndexPrevious);
    if ((prev && (*prev != 0u)) || (next && (*next != 0u)))
    {
        JLOG(j.fatal()) << "Invariant failed: Loan Broker with zero "
                           "OwnerCount has multiple directory pages";
        return false;
    }
    auto const indexes = dir->getFieldV256(sfIndexes);
    if (indexes.size() > maxHoldings)
    {
        JLOG(j.fatal()) << "Invariant failed: Loan Broker with zero "
                           "OwnerCount has multiple indexes in the Directory root";
        return false;
    }
    return std::ranges::all_of(indexes.value(), [&](uint256 const& index) {
        auto const sle = view.read(keylet::unchecked(index));
        if (!sle)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker directory corrupt";
            return false;
        }
        if (sle->getType() != ltRIPPLE_STATE && sle->getType() != ltMPTOKEN)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker with zero "
                               "OwnerCount has an unexpected entry in the directory";
            return false;
        }
        return true;
    });
}

std::optional<ValidLoanBroker::BalanceDelta>
ValidLoanBroker::holdingDelta(AccountID const& account, Asset const& asset) const
{
    uint256 key;
    bool negate = false;
    if (asset.holds<MPTIssue>())
    {
        key = keylet::mptoken(asset.get<MPTIssue>().getMptID(), account).key;
    }
    else if (asset.native())
    {
        key = keylet::account(account).key;
    }
    else
    {
        key = keylet::trustLine(account, asset.get<Issue>()).key;
        // A RippleState balance is the low account's; the high account holds its negation.
        negate = account > asset.getIssuer();
    }
    auto const it = balanceDeltas_.find(key);
    if (it == balanceDeltas_.end())
        return std::nullopt;
    BalanceDelta delta = it->second;
    if (negate)
        delta.delta = -delta.delta;
    return delta;
}

/* Every amount on the holding goes through loanLineSend: an outflow is rounded to the holding's
 * last digit, so the holding lands exactly and the field it leaves falls by exactly what was sent;
 * an inflow lands on the holding's last digit and the field records the gain rounded down. So each
 * field a transaction changes rounds once: an inflow it records below the gain by less than one
 * unit of its own last digit, a full return forgiving less than one unit of the holding's, a
 * set-off's remainder rounded once into the cover or the Loan. Each unit is at most one unit of
 * the largest balance the holding reaches. On every path inflows come before outflows, and each
 * field falls by at least what the holding pays from it, so that balance is at most the larger of
 * the balance before and the balance after plus the fields' falls.
 */
Number
ValidLoanBroker::lineRoundingAllowance(
    ReadView const& view,
    AccountID const& pseudo,
    Asset const& asset,
    Number const& lineDelta,
    CollateralChange const& records)
{
    if (asset.integral())
        return Number{};
    Number const after = loanLineBalance(view, pseudo, asset);
    NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
    Number const peak = std::max(abs(after - lineDelta), abs(after) + records.falls);
    return Number{records.changed} * Number{1, STAmount{asset, peak}.exponent()};
}

/* The liquidator's collateral and vault-asset changes, with an XRP fee it paid added back, are
 * what it received and paid. A Borrower liquidating its own Loan also receives the surplus once
 * the Loan is settled, so a settled Loan left without collateral is not checked for one. The
 * bound is rounded up to the collateral's precision, as the seizure is rounded down. Each trust
 * line rounds its own change to 16 digits, so what was received may read up to one unit of its
 * balance more, and what was paid one unit less, than was sent. The seizure is priced from the
 * Vault and cover credits after rounding, which are what the liquidator sends.
 */
bool
ValidLoanBroker::finalizeLiquidation(
    STTx const& tx,
    XRPAmount fee,
    ReadView const& view,
    beast::Journal const& j) const
{
    if (tx.getTxnType() != ttLOAN_PAY || !tx.isFlag(tfLoanLiquidate))
        return true;
    auto const loan = view.read(keylet::loan(tx[sfLoanID]));
    auto const broker = loan ? view.read(keylet::loanBroker(loan->at(sfLoanBrokerID))) : nullptr;
    auto const vault = broker ? view.read(keylet::vault(broker->at(sfVaultID))) : nullptr;
    if (!vault)
        return true;
    auto const collateralAsset = broker->at(~sfCollateralAsset);
    Asset const vaultAsset = vault->at(sfAsset);
    if (!collateralAsset || *collateralAsset == vaultAsset)
        return true;

    AccountID const liquidator = tx[sfAccount];
    FeePayer const feePayer = Transactor::getFeePayer(view, tx);
    // The fee leaves the liquidator only when it pays it; a sponsor is never sfAccount.
    auto const feeIn = [&](Asset const& asset) {
        return asset.native() && feePayer.id == liquidator ? Number{fee.drops()} : Number{};
    };
    // One unit at the exponent of a non-integral asset's balance; 0 for an integral asset.
    auto const roundingUnit = [](Asset const& asset, std::optional<BalanceDelta> const& held) {
        return held && !asset.integral() ? Number{1, held->exponent} : Number{};
    };
    auto const collateralHeld = holdingDelta(liquidator, *collateralAsset);
    Number const received = collateralHeld.value_or(BalanceDelta{}).delta + feeIn(*collateralAsset);
    if (received <= beast::kZero)
        return true;
    if (liquidator == loan->at(sfBorrower) && loanCollateral(*loan) == beast::kZero &&
        (loan->isFlag(lsfLoanDefault) ? loanRecoveryClaims(loan) == beast::kZero
                                      : loan->at(sfPaymentRemaining) == 0))
        return true;

    auto const price = collateralPrice(view, broker, vaultAsset);
    if (!price)
    {
        JLOG(j.fatal()) << "Invariant failed: liquidation seized collateral without a price";
        return false;
    }
    auto const vaultHeld = holdingDelta(liquidator, vaultAsset);
    Number const paid = -vaultHeld.value_or(BalanceDelta{}).delta - feeIn(vaultAsset) +
        roundingUnit(vaultAsset, vaultHeld);
    Number const unity{kTenthBipsPerUnity.value()};
    Number const bound =
        paid * (unity + broker->at(~sfLiquidationBonus).value_or(0)) / unity / price->high;
    // A positive bound too large for the collateral asset exceeds anything received.
    bool withinBound = bound > beast::kZero;
    if (isRepresentable(*collateralAsset, bound))
    {
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        withinBound = received - roundingUnit(*collateralAsset, collateralHeld) <=
            Number{STAmount{*collateralAsset, bound}};
    }
    if (!withinBound)
    {
        JLOG(j.fatal()) << "Invariant failed: liquidation seized more collateral than its "
                           "repayment and bonus";
        return false;
    }
    return true;
}

bool
ValidLoanBroker::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const fee,
    ReadView const& view,
    beast::Journal const& j)
{
    // Loan Brokers will not exist on ledger if the Lending Protocol amendment
    // is not enabled, so there's no need to check it.

    // Deletion invariants (featureLendingProtocolV1_1). At most one
    // LoanBroker may be removed per transaction, and only by
    // ttLOAN_BROKER_DELETE, and only when its pre-state OwnerCount is zero and
    // its pre-state DebtTotal is zero to the precision of the vault asset. The
    // DebtTotal check complements ValidLoan's
    // LoanBrokerDelete-must-not-touch-any-loan rule: even a broker that has
    // finished paying off every loan may still hold non-zero exposure until
    // its LoanBrokerCoverWithdraw settles, and neither state is safe to
    // delete.
    if (view.rules().enabled(featureLendingProtocolV1_1))
    {
        if (multipleBrokerDeletions_)
        {
            JLOG(j.fatal())
                << "Invariant failed: more than one Loan Broker deleted in a single transaction";
            return false;
        }
        if (deletedBroker_)
        {
            if (tx.getTxnType() != ttLOAN_BROKER_DELETE)
            {
                JLOG(j.fatal()) << "Invariant failed: " <<  //
                    "Loan Broker deleted by a transaction other than LoanBrokerDelete";
                return false;
            }
            // Mirror LoanBrokerDelete::preclaim, which accepts a DebtTotal
            // that rounds to zero at the vault's AssetsTotal scale rather than
            // requiring an exact zero. Requiring more here would turn a
            // transaction the transactor deliberately permits into an
            // invariant failure.
            if (auto const debtTotal = deletedBroker_->at(sfDebtTotal); debtTotal != beast::kZero)
            {
                // The erased broker is also collected in brokers_, and that
                // loop reports a missing vault, so no separate diagnostic is
                // needed here. Without a vault there is no scale to round at,
                // so the residue cannot be excused as dust.
                auto const vault = view.read(keylet::vault(deletedBroker_->at(sfVaultID)));
                if (!vault ||
                    roundToAsset(
                        Asset{vault->at(sfAsset)},
                        debtTotal,
                        getVaultScale(vault),
                        Number::RoundingMode::TowardsZero) != beast::kZero)
                {
                    JLOG(j.fatal())
                        << "Invariant failed: Loan Broker deleted with non-zero debt total";
                    return false;
                }
            }
            if (deletedBroker_->at(sfOwnerCount) != 0)
            {
                JLOG(j.fatal())
                    << "Invariant failed: Loan Broker deleted with non-zero owner count";
                return false;
            }
        }
    }

    for (auto const& line : lines_)
    {
        for (auto const& field : {&sfLowLimit, &sfHighLimit})
        {
            auto const account = view.read(keylet::account(line->at(*field).getIssuer()));
            // This Invariant doesn't know about the rules for Trust Lines, so
            // if the account is missing, don't treat it as an error. This
            // loop is only concerned with finding Broker pseudo-accounts
            if (account && account->isFieldPresent(sfLoanBrokerID))
            {
                auto const& loanBrokerID = account->at(sfLoanBrokerID);
                // create an entry if one doesn't already exist
                brokers_.emplace(loanBrokerID, BrokerInfo{});
            }
        }
    }
    for (auto const& mpt : mpts_)
    {
        auto const account = view.read(keylet::account(mpt->at(sfAccount)));
        // This Invariant doesn't know about the rules for MPTokens, so
        // if the account is missing, don't treat is as an error. This
        // loop is only concerned with finding Broker pseudo-accounts
        if (account && account->isFieldPresent(sfLoanBrokerID))
        {
            auto const& loanBrokerID = account->at(sfLoanBrokerID);
            // create an entry if one doesn't already exist
            brokers_.emplace(loanBrokerID, BrokerInfo{});
        }
    }

    bool const brokersValid = std::ranges::all_of(brokers_, [&](auto const& entry) {
        auto const& [brokerID, broker] = entry;
        auto const& after =
            broker.brokerAfter ? broker.brokerAfter : view.read(keylet::loanBroker(brokerID));

        if (!after)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker missing";
            return false;
        }

        auto const& before = broker.brokerBefore;
        auto const vault = view.read(keylet::vault(after->at(sfVaultID)));
        if (!vault)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker vault ID is invalid";
            return false;
        }
        auto const& vaultAsset = vault->at(sfAsset);
        auto const collateralAsset = after->at(~sfCollateralAsset);

        if (view.rules().enabled(featureLendingProtocolV1_2))
        {
            auto const domainID = after->at(~sfDomainID);
            if (domainID && !after->isFlag(lsfLoanBrokerPrivate))
            {
                JLOG(j.fatal()) << "Invariant failed: DomainID is set on public Loan Broker";
                return false;
            }
            // LoanBrokerSet rejects a zero DomainID
            if (domainID && *domainID == beast::kZero)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan Broker DomainID is zero";
                return false;
            }

            if ((after->getFlags() & ~lsfLoanBrokerPrivate) != 0)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan Broker contains an unknown flag";
                return false;
            }
        }

        // If `LoanBroker.OwnerCount = 0` the `DirectoryNode` will have at most
        // one node (the root), which will only hold entries for `RippleState`
        // or `MPToken` objects: the vault asset's and, for collateral in another
        // asset, the collateral's.
        if (after->at(sfOwnerCount) == 0)
        {
            auto const dir = view.read(keylet::ownerDir(after->at(sfAccount)));
            if (dir)
            {
                std::size_t const maxHoldings =
                    collateralAsset && *collateralAsset != Asset{vaultAsset} ? 2 : 1;
                if (!goodZeroDirectory(view, dir, maxHoldings, j))
                {
                    return false;
                }
            }
        }
        if (before && before->at(sfLoanSequence) > after->at(sfLoanSequence))
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker sequence number "
                               "decreased";
            return false;
        }
        if (after->at(sfDebtTotal) < 0)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker debt total is negative";
            return false;
        }
        if (after->at(sfCoverAvailable) < 0)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker cover available is negative";
            return false;
        }
        auto const pseudoBalance = accountHolds(
            view,
            after->at(sfAccount),
            vaultAsset,
            FreezeHandling::IgnoreFreeze,
            AuthHandling::IgnoreAuth,
            j);
        // The pseudo-account's collateral balance moves with its Loans' collateral and, for
        // collateral in the vault asset, the cover. A deleted broker's cover is not zeroed.
        if (collateralAsset && tx.getTxnType() != ttLOAN_BROKER_DELETE)
        {
            Number const lineDelta =
                holdingDelta(after->at(sfAccount), *collateralAsset).value_or(BalanceDelta{}).delta;
            auto const loans = collateralChanges_.find(brokerID);
            CollateralChange records =
                loans == collateralChanges_.end() ? CollateralChange{} : loans->second;
            if (*collateralAsset == Asset{vaultAsset} && broker.brokerAfter)
            {
                Number const coverChange = after->at(sfCoverAvailable) -
                    (before ? Number{before->at(sfCoverAvailable)} : Number{});
                records.delta += coverChange;
                if (coverChange != beast::kZero)
                {
                    records.falls += std::max(-coverChange, Number{});
                    ++records.changed;
                }
            }
            Number const kept = lineDelta - records.delta;
            Number const forgiven = lineRoundingAllowance(
                view, after->at(sfAccount), *collateralAsset, lineDelta, records);
            if (kept < beast::kZero || (kept > beast::kZero && kept >= forgiven))
            {
                JLOG(j.fatal()) << "Invariant failed: Loan Broker collateral balance change "
                                   "differs from its Loans and cover";
                return false;
            }
        }

        // Collateral in the vault asset adds to the pseudo-account balance beyond the cover, so
        // only the cover's upper bound holds, whatever the rules.
        bool const holdsVaultAssetCollateral = collateralAsset == Asset{vaultAsset};
        if (after->at(sfCoverAvailable) < pseudoBalance && !holdsVaultAssetCollateral)
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Broker cover available "
                               "is less than pseudo-account asset balance";
            return false;
        }

        if (view.rules().enabled(fixCleanup3_1_3) || holdsVaultAssetCollateral)
        {
            // Don't check the balance when LoanBroker is deleted,
            // sfCoverAvailable is not zeroed
            if (tx.getTxnType() != ttLOAN_BROKER_DELETE &&
                after->at(sfCoverAvailable) > pseudoBalance)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan Broker cover available is greater "
                                   "than pseudo-account asset balance";
                return false;
            }
        }
        return true;
    });
    return brokersValid && finalizeLiquidation(tx, fee, view, j);
}

}  // namespace xrpl
