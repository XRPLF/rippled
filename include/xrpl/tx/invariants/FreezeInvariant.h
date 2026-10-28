#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <map>
#include <optional>
#include <vector>

namespace xrpl {

/**
 * @brief Invariant: frozen trust line balance change is not allowed.
 *
 * We iterate all affected trust lines and ensure that they don't have
 * unexpected change of balance if they're frozen.
 */
class TransfersNotFrozen
{
    struct BalanceChange
    {
        SLE::const_pointer const line;
        int const balanceChangeSign;
    };

    struct IssuerChanges
    {
        std::vector<BalanceChange> senders;
        std::vector<BalanceChange> receivers;
        // Whether the group's account owed the counterparty (i.e. was the
        // issuer) on at least one of these lines before or after the change.
        bool hasIssuerLeg = false;
    };

    // Effective per-endpoint trust-line balance surrounding a change, using
    // the same zero-substitution logic as calculateEffectiveBalances for
    // dynamically created/deleted lines. Both fields are from the Low
    // account's perspective (the storage convention).
    struct EffectiveBalances
    {
        STAmount before;
        STAmount after;
    };

    using ByIssuer = std::map<Issue, IssuerChanges>;
    ByIssuer balanceChanges_;

    std::map<AccountID, SLE::const_pointer const> possibleIssuers_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);

private:
    bool
    isValidEntry(SLE::ConstRef before, SLE::ConstRef after);

    static EffectiveBalances
    calculateEffectiveBalances(SLE::ConstRef before, SLE::ConstRef after, bool isDelete);

    void
    recordBalance(Issue const& issue, BalanceChange change, bool isIssuerLeg);

    void
    recordBalanceChanges(SLE::ConstRef after, EffectiveBalances const& balances);

    SLE::const_pointer
    findIssuer(AccountID const& issuerID, ReadView const& view);

    static bool
    validateIssuerChanges(
        SLE::ConstRef issuer,
        IssuerChanges const& changes,
        STTx const& tx,
        beast::Journal const& j,
        bool enforce,
        bool fixOverrideFreeze,
        bool fixIssuerGrouping,
        std::optional<LoanDefaultFreezeExemptAccounts> const& loanDefaultAccounts);

    static bool
    validateFrozenState(
        BalanceChange const& change,
        bool high,
        STTx const& tx,
        beast::Journal const& j,
        bool enforce,
        bool globalFreeze,
        bool fixOverrideFreeze,
        bool fixIssuerGrouping,
        std::optional<LoanDefaultFreezeExemptAccounts> const& loanDefaultAccounts);
};

}  // namespace xrpl
