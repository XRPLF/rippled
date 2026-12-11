#pragma once

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace xrpl {

class ValidMPTIssuance
{
    std::uint32_t mptIssuancesCreated_ = 0;
    std::uint32_t mptIssuancesDeleted_ = 0;

    std::uint32_t mptokensCreated_ = 0;
    std::uint32_t mptokensDeleted_ = 0;
    // non-MPT transactions may attempt to create
    // MPToken by an issuer
    bool mptCreatedByIssuer_ = false;

    /**
     * sfReferenceHolding is intended to be set exactly once at vault
     * creation and immutable thereafter; true when that rule was violated.
     */
    bool referenceHoldingSetOnCreate_ = false;

    /**
     * True when sfReferenceHolding was mutated on an existing MPTokenIssuance.
     */
    bool referenceHoldingMutated_ = false;

    /**
     * Flags cleared on an existing MPTokenIssuance, except lsfMPTLocked,
     * which tfMPTUnlock clears legitimately. Every other issuance flag is
     * fixed at creation or set-once via MPTokenIssuanceSet, so any bit
     * accumulated here is a bug. Enforced post-fixCleanup3_5_0.
     */
    std::uint32_t issuanceFlagsCleared_ = 0;

    /**
     * MPTokens and RippleStates deleted during apply. finalize() checks each
     * holder's AccountRoot to detect vault pseudo-account holdings deleted
     * outside VaultDelete. All these checks are gated on fixCleanup3_2_0.
     *
     * Under fixCleanup3_5_0, finalize() also rejects any MPToken erased with
     * a non-zero sfMPTAmount.
     */
    std::vector<std::shared_ptr<SLE const>> deletedHoldings_;

public:
    /**
     * @brief Track MPT issuance and holding creations, deletions, and
     * mutations.
     *
     * @param isDelete Whether the ledger entry is being deleted.
     * @param before The ledger entry before transaction application.
     * @param after The ledger entry after transaction application.
     */
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after);

    /**
     * @brief Verify MPT issuance invariants after transaction application.
     *
     * @param tx The transaction being checked.
     * @param result The transaction result code.
     * @param fee The fee charged by the transaction.
     * @param view The ledger view after transaction application.
     * @param j Journal used for diagnostics.
     * @return true if the invariant checks pass, otherwise false.
     */
    [[nodiscard]] bool
    finalize(
        STTx const& tx,
        TER const result,
        XRPAmount const fee,
        ReadView const& view,
        beast::Journal const& j) const;
};

/**
 * @brief Invariants: an MPTokenIssuance counts the Loans denominated in it
 *
 * Enforced from fixLendingProtocolV1_2. A new issuance has no ReferenceCount, and an
 * issuance is not deleted if its count is non-zero before or after the transaction.
 *
 * The count is the number of counted Loans in that MPT that still have payments
 * remaining. A Loan is counted when its Vault is FixedPrecision and holds an MPT, see
 * loanCountedIssue(). Only LoanSet raises a count, and only LoanPay and LoanManage lower
 * one, by 1 and on a single issuance. It goes up if and only if a counted Loan in that MPT
 * is created, and down if and only if one is paid off or defaulted (its PaymentRemaining
 * reaches zero). A Loan that is not counted never moves a count.
 */
class ValidMPTIssuanceReferenceCount
{
    // Keys of the MPTokenIssuances whose ReferenceCount went up by exactly one.
    std::vector<UInt256> increasedIssuances_;
    // Keys of the MPTokenIssuances whose ReferenceCount went down by exactly one.
    std::vector<UInt256> decreasedIssuances_;
    std::vector<SLE::const_pointer> createdLoans_;
    // Loans whose PaymentRemaining went from above zero to zero.
    std::vector<SLE::const_pointer> endedLoans_;
    bool countSetOnCreate_ = false;
    bool countChangedByMoreThanOne_ = false;
    bool referencedIssuanceDeleted_ = false;

public:
    /**
     * @brief Track ReferenceCount changes and the Loans created or ended.
     *
     * @param isDelete Whether the ledger entry is being deleted.
     * @param before The ledger entry before transaction application.
     * @param after The ledger entry after transaction application.
     */
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after);

    /**
     * @brief Verify that every ReferenceCount change matches a Loan in that MPT.
     *
     * @param tx The transaction being checked.
     * @param result The transaction result code.
     * @param fee The fee charged by the transaction.
     * @param view The ledger view after transaction application.
     * @param j Journal used for diagnostics.
     * @return true if the invariant checks pass, otherwise false.
     */
    [[nodiscard]] bool
    finalize(
        STTx const& tx,
        TER const result,
        XRPAmount const fee,
        ReadView const& view,
        beast::Journal const& j);
};

/**
 * @brief Verify public MPT amount and outstanding amount accounting.
 *
 * Checks that OutstandingAmount does not exceed MaximumAmount and that
 * OutstandingAmount after application equals OutstandingAmount before
 * application plus the net holder balance delta.
 *
 * From fixLendingProtocolV1_2 the net holder balance delta is compared exactly.
 * Without the amendment it is taken modulo 2^64, so a delta that is a multiple
 * of 2^64 counts as no change.
 */
class ValidMPTBalanceChanges
{
    enum class Order { Before = 0, After = 1 };
    struct MPTData
    {
        std::array<std::int64_t, 2> outstanding{};
        // sum (MPT after - MPT before). Each holder is capped at 2^63 - 1, so
        // the sum of three or more can exceed std::int64_t.
        boost::multiprecision::int128_t mptAmount{0};
    };

    // true if OutstandingAmount > MaximumAmount in after for any MPT
    bool overflow_{false};
    // mptid:MPTData
    HashMap<UInt192, MPTData> data_;

public:
    /**
     * @brief Track MPT amount and outstanding amount changes.
     *
     * @param isDelete Whether the ledger entry is being deleted.
     * @param before The ledger entry before transaction application.
     * @param after The ledger entry after transaction application.
     */
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after);

    /**
     * @brief Verify public MPT payment accounting invariants.
     *
     * @param tx The transaction being checked.
     * @param result The transaction result code.
     * @param fee The fee charged by the transaction.
     * @param view The ledger view after transaction application.
     * @param j Journal used for diagnostics.
     * @return true if the invariant checks pass, otherwise false.
     */
    bool
    finalize(
        STTx const& tx,
        TER const result,
        XRPAmount const fee,
        ReadView const& view,
        beast::Journal const& j);
};

/**
 * @brief Invariants: Confidential MPToken consistency
 *
 * - Convert/ConvertBack symmetry:
 * Regular MPToken balance change (±X) == COA (Confidential Outstanding Amount) change (∓X)
 * - Cannot delete MPToken with non-zero confidential state:
 * Cannot delete if any of sfConfidentialBalanceSpending, sfConfidentialBalanceInbox,
 * sfIssuerEncryptedBalance or sfAuditorEncryptedBalance is present, and the issuance's
 * sfConfidentialOutstandingAmount is non-zero. Mirrors MPTokenAuthorize::preclaim.
 * - Privacy flag consistency:
 * MPToken confidential balance fields can only be created or changed if
 * lsfMPTCanHoldConfidentialBalance is set on the issuance.
 * - Encrypted field existence consistency:
 * If sfConfidentialBalanceSpending/sfConfidentialBalanceInbox exists, then
 * sfIssuerEncryptedBalance must also exist (and vice versa). If
 * sfAuditorEncryptedBalance exists, then those core encrypted balance fields
 * must also exist.
 * - COA <= OutstandingAmount:
 * Confidential outstanding balance cannot exceed total outstanding.
 * - Verifies sfConfidentialBalanceVersion is changed whenever sfConfidentialBalanceSpending is
 * modified on an MPToken.
 */
class ValidConfidentialMPToken
{
    struct Changes
    {
        std::int64_t mptAmountDelta = 0;
        std::int64_t coaDelta = 0;
        std::int64_t outstandingDelta = 0;
        SLE::const_pointer issuance;
        bool deletedWithEncrypted = false;
        // True when an erased MPToken had a non-zero pre-tx public balance.
        bool deletedWithBalanceBefore = false;
        bool badConsistency = false;
        bool badCOA = false;
        bool changesConfidentialFields = false;
        bool badVersion = false;
    };
    std::map<UInt192, Changes> changes_;

public:
    /**
     * @brief Track confidential MPT balance, issuance, and version changes.
     *
     * @param isDelete Whether the ledger entry is being deleted.
     * @param before The ledger entry before transaction application.
     * @param after The ledger entry after transaction application.
     */
    void
    visitEntry(
        bool isDelete,
        std::shared_ptr<SLE const> const& before,
        std::shared_ptr<SLE const> const& after);

    /**
     * @brief Verify confidential MPT accounting and encrypted-field
     * invariants.
     *
     * @param tx The transaction being checked.
     * @param result The transaction result code.
     * @param fee The fee charged by the transaction.
     * @param view The ledger view after transaction application.
     * @param j Journal used for diagnostics.
     * @return true if the invariant checks pass, otherwise false.
     */
    bool
    finalize(
        STTx const& tx,
        TER const result,
        XRPAmount const fee,
        ReadView const& view,
        beast::Journal const& j);
};

class ValidMPTTransfer
{
    struct Value
    {
        std::optional<std::uint64_t> amtBefore;
        std::optional<std::uint64_t> amtAfter;
    };
    // MPTID: {holder: Value}
    HashMap<UInt192, HashMap<AccountID, Value>> amount_;
    // Deleted MPToken
    // MPToken key: true if MPTAuthorized is set
    HashMap<UInt256, bool> deletedAuthorized_;
    // Every touched AccountRoot (not only pseudos):
    // AccountID -> whether it was a pseudo-account BEFORE this transaction
    // applied. Needed because a transaction may erase a pseudo-account and
    // move MPT out of it in the same transaction; by finalize() time the
    // view no longer shows it as a pseudo-account (or as existing at all).
    // False entries freeze the pre-tx classification for touched non-pseudos.
    HashMap<AccountID, bool> pseudoAccountsBefore_;

public:
    /**
     * @brief Track MPT balance changes and deleted authorization state.
     *
     * @param isDelete Whether the ledger entry is being deleted.
     * @param before The ledger entry before transaction application.
     * @param after The ledger entry after transaction application.
     */
    void
    visitEntry(
        bool isDelete,
        std::shared_ptr<SLE const> const& before,
        std::shared_ptr<SLE const> const& after);

    /**
     * @brief Verify MPT transfer authorization invariants.
     *
     * @param tx The transaction being checked.
     * @param result The transaction result code.
     * @param fee The fee charged by the transaction.
     * @param view The ledger view after transaction application.
     * @param j Journal used for diagnostics.
     * @return true if the invariant checks pass, otherwise false.
     */
    bool
    finalize(
        STTx const& tx,
        TER const result,
        XRPAmount const fee,
        ReadView const& view,
        beast::Journal const& j);

private:
    /**
     * @brief Check whether a holder is authorized to send or receive an MPToken.
     *
     * Deleted MPToken SLEs are no longer present in the view by the time
     * finalize() runs, so their authorization state is captured during
     * visitEntry() and stored in deletedAuthorized_. For deleted MPTokens,
     * returns true if reqAuth is false or lsfMPTAuthorized was set at deletion.
     * For existing MPTokens, returns the result of requireAuth().
     *
     * @param view The ledger view after transaction application.
     * @param mptid The MPToken issuance ID.
     * @param holder The holder account being checked.
     * @param requireAuth Whether the issuance requires explicit authorization.
     * @return true if the holder is authorized, otherwise false.
     */
    [[nodiscard]] bool
    isAuthorized(
        ReadView const& view,
        MPTID const& mptid,
        AccountID const& holder,
        bool requireAuth) const;
};

}  // namespace xrpl
