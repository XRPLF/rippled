#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/invariants/AMMInvariant.h>
#include <xrpl/tx/invariants/BallotInvariant.h>
#include <xrpl/tx/invariants/CosignerInvariant.h>
#include <xrpl/tx/invariants/CouponInvariant.h>
#include <xrpl/tx/invariants/DirectoryInvariant.h>
#include <xrpl/tx/invariants/FirewallInvariant.h>
#include <xrpl/tx/invariants/FreezeInvariant.h>
#include <xrpl/tx/invariants/LoanBrokerInvariant.h>
#include <xrpl/tx/invariants/LoanInvariant.h>
#include <xrpl/tx/invariants/MPTInvariant.h>
#include <xrpl/tx/invariants/ManifestInvariant.h>
#include <xrpl/tx/invariants/NFTInvariant.h>
#include <xrpl/tx/invariants/PQPublicKeyInvariant.h>
#include <xrpl/tx/invariants/PermissionedDEXInvariant.h>
#include <xrpl/tx/invariants/PermissionedDomainInvariant.h>
#include <xrpl/tx/invariants/PerpInvariant.h>
#include <xrpl/tx/invariants/RepoInvariant.h>
#include <xrpl/tx/invariants/SponsorshipInvariant.h>
#include <xrpl/tx/invariants/SubscriptionInvariant.h>
#include <xrpl/tx/invariants/TokenIssuanceInvariant.h>
#include <xrpl/tx/invariants/VaultAccrualInvariant.h>
#include <xrpl/tx/invariants/VaultInvariant.h>
#include <xrpl/tx/invariants/VaultPositionsInvariant.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl {

#if GENERATING_DOCS
/**
 * @brief Prototype for invariant check implementations.
 *
 * __THIS CLASS DOES NOT EXIST__ - or rather it exists in documentation only to
 * communicate the interface required of any invariant checker. Any invariant
 * check implementation should implement the public methods documented here.
 *
 * ## Rules for implementing `finalize`
 *
 * ### Invariants must run regardless of transaction result
 *
 * An invariant's `finalize` method MUST perform meaningful checks even when
 * the transaction has failed (i.e., `!isTesSuccess(tec)`). The following
 * pattern is almost certainly wrong and must never be used:
 *
 * @code
 * // WRONG: skipping all checks on failure defeats the purpose of invariants
 * if (!isTesSuccess(tec))
 *     return true;
 * @endcode
 *
 * The entire purpose of invariants is to detect and prevent the impossible.
 * A bug or exploit could cause a failed transaction to mutate ledger state in
 * unexpected ways. Invariants are the last line of defense against such
 * scenarios.
 *
 * In general: an invariant that expects a domain-specific state change to
 * occur (e.g., a new object being created) should only expect that change
 * when the transaction succeeded. A failed VaultCreate must not have created
 * a Vault. A failed LoanSet must not have created a Loan.
 *
 * Also be aware that failed transactions, regardless of type, carry no
 * Privileges. Any privilege-gated checks must therefore also be applied to
 * failed transactions.
 */
class InvariantChecker_PROTOTYPE
{
public:
    explicit InvariantChecker_PROTOTYPE() = default;

    /**
     * @brief called for each ledger entry in the current transaction.
     *
     * @param isDelete true if the SLE is being deleted.
     * @param before ledger entry before modification by the transaction. `before` will be null if
     *  the entry is new.
     * @param after ledger entry after modification by the transaction. Always non-null. When
     *  deleting, `after` may differ from `before`. Whether that is important is up to the
     *  individual invariant check.
     *
     * @note `after` IS NEVER NULL. `isDelete` is the only correct way to check for deletions.
     *  Do not make logic or branching decisions on whether on `after` is set, because it will
     *  always be set. Treat a null `after` as a programming error (with XRPL_ASSERT). An
     *  invariant MAY check for null defensively, if it makes more sense, but an assertion is
     *  preferred for new invariants.
     */
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after);

    /**
     * @brief called after all ledger entries have been visited to determine
     * the final status of the check.
     *
     * This method MUST perform meaningful checks even when `tec` indicates a
     * failed transaction. See the class-level documentation for the rules
     * governing how failed transactions must be handled.
     *
     * @param tx the transaction being applied
     * @param tec the current TER result of the transaction
     * @param fee the fee actually charged for this transaction
     * @param view a ReadView of the ledger being modified
     * @param j journal for logging
     *
     * @return true if check passes, false if it fails
     */
    bool
    finalize(
        STTx const& tx,
        TER const tec,
        XRPAmount const fee,
        ReadView const& view,
        beast::Journal const& j);
};
#endif

/**
 * @brief Invariant: We should never charge a transaction a negative fee or a
 * fee that is larger than what the transaction itself specifies.
 *
 * We can, in some circumstances, charge less.
 */
class TransactionFeeCheck
{
public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    static bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

/**
 * @brief Invariant: A transaction must not create XRP and should only destroy
 * the XRP fee.
 *
 * We iterate through all account roots, payment channels and escrow entries
 * that were modified and calculate the net change in XRP caused by the
 * transactions.
 */
class XRPNotCreated
{
    boost::multiprecision::int128_t drops_ = 0;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: we cannot remove an account ledger entry
 *
 * We iterate all account roots that were modified, and ensure that any that
 * were present before the transaction was applied continue to be present
 * afterwards unless they were explicitly deleted by a successful
 * AccountDelete transaction.
 */
class AccountRootsNotDeleted
{
    std::uint32_t accountsDeleted_ = 0;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: a deleted account must not have any objects left
 *
 * We iterate all deleted account roots, and ensure that there are no
 * objects left that are directly accessible with that account's ID.
 *
 * There should only be one deleted account, but that's checked by
 * AccountRootsNotDeleted. This invariant will handle multiple deleted account
 * roots without a problem.
 */
class AccountRootsDeletedClean
{
    // Pair is <before, after>. Before is used for most of the checks, so that
    // if, for example, an object ID field is cleared, but the object is not
    // deleted, it can still be found. After is used specifically for any checks
    // that are expected as part of the deletion, such as zeroing out the
    // balance.
    std::vector<std::pair<SLE::const_pointer, SLE::const_pointer>> accountsDeleted_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

/**
 * @brief Invariant: An account XRP balance must be in XRP and take a value
 *                   between 0 and kInitialXrp drops, inclusive.
 *
 * We iterate all account roots modified by the transaction and ensure that
 * their XRP balances are reasonable.
 */
class XRPBalanceChecks
{
    bool bad_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: corresponding modified ledger entries should match in type
 *                   and added entries should be a valid type.
 */
class LedgerEntryTypesMatch
{
    bool typeMismatch_ = false;
    bool invalidTypeAdded_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: Trust lines using XRP are not allowed.
 *
 * We iterate all the trust lines created by this transaction and ensure
 * that they are against a valid issuer.
 */
class NoXRPTrustLines
{
    bool xrpTrustLine_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: Trust lines with deep freeze flag are not allowed if normal
 * freeze flag is not set.
 *
 * We iterate all the trust lines created by this transaction and ensure
 * that they don't have deep freeze flag set without normal freeze flag set.
 */
class NoDeepFreezeTrustLinesWithoutFreeze
{
    bool deepFreezeWithoutFreeze_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: offers should be for non-negative amounts and must not
 *                   be XRP to XRP.
 *
 * Examine all offers modified by the transaction and ensure that there are
 * no offers which contain negative amounts or which exchange XRP for XRP.
 */
class NoBadOffers
{
    bool bad_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: contingent offers honor their execution floor.
 *
 * An offer carrying lsfAllOrNone must be consumed in its entirety or not at
 * all: a modification that leaves the offer present but reduces its TakerGets
 * is a partial fill, which is forbidden. An offer carrying sfMinQuantity must
 * never be reduced by less than min(sfMinQuantity, its prior remaining size)
 * in one transaction.
 */
class ValidContingentOffers
{
    bool bad_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: an escrow entry must take a value between 0 and
 *                   kInitialXrp drops exclusive.
 */
class NoZeroEscrow
{
    bool bad_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: a token payment channel must stay structurally consistent.
 *
 * For any non-XRP `PayChannel` (only reachable once `featureTokenPaychan` is
 * enabled): the paid-out `sfBalance` must never exceed the locked `sfAmount`,
 * `sfBalance` and `sfAmount` must name the same asset, `sfBalance` must never
 * decrease, and neither may go negative. This guards every operation that
 * mutates a channel (create, fund, claim, clawback) against corrupting the
 * amount/balance relationship.
 */
class ValidPaymentChannel
{
    bool bad_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: a new account root must be the consequence of a payment,
 *                   must have the right starting sequence, and the payment
 *                   may not create more than one new account root.
 */
class ValidNewAccountRoot
{
    std::uint32_t accountsCreated_ = 0;
    std::uint32_t accountSeq_ = 0;
    bool pseudoAccount_ = false;
    std::uint32_t flags_ = 0;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariant: Token holder's trustline/MPT balance cannot be invalid
 * after Clawback.
 *
 * We iterate all the trust lines affected by this transaction and ensure
 * that no more than one trustline is modified, and also holder's balance is
 * non-negative. When featureMPTokensV2 is enabled, also verify the holder's
 * raw trustline/MPToken balance decreased by the clawed amount.
 */
class ValidClawback
{
    struct EntryChange
    {
        SLE::const_pointer before;
        SLE::const_pointer after;
    };

    std::uint32_t trustlinesChanged_ = 0;
    std::uint32_t mptokensChanged_ = 0;
    EntryChange iou_;
    EntryChange mpt_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/**
 * @brief Invariants: Pseudo-accounts have valid and consistent properties
 *
 * Pseudo-accounts have certain properties, and some of those properties are
 * unique to pseudo-accounts. Check that all pseudo-accounts are following the
 * rules, and that only pseudo-accounts look like pseudo-accounts.
 *
 * Post-fixCleanup3_5_0, a pseudo-account also owns only entries that belong
 * to its own AMM, Vault or LoanBroker:
 * - AMM: its AMM entry, its holdings of the two pool assets, and the trust
 *   lines of its LP token,
 * - Vault: its share MPTokenIssuance, its holding of the vault asset, and the
 *   LoanBrokers operating on this vault,
 * - LoanBroker: its Loans and its holding of the vault asset (the cover).
 *
 * A pseudo-account cannot sign transactions, so it could never accept or
 * remove any other object linked into its owner directory. Such an object
 * would pin the directory and block deletion of the owning object.
 */
class ValidPseudoAccounts
{
    std::vector<std::string> errors_;

    // Entries newly linked into owner directories, keyed by the directory
    // owner. Whether an owner is a pseudo-account is decided in finalize,
    // where the view is available.
    std::map<AccountID, std::vector<uint256>> ownerDirAdditions_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

/**
 * @brief Invariants: Some fields are unmodifiable
 *
 * Check that any fields specified as unmodifiable are not modified when the
 * object is modified. Creation and deletion are ignored.
 *
 */
class NoModifiedUnmodifiableFields
{
    // Pair is <before, after>.
    std::set<std::pair<SLE::const_pointer, SLE::const_pointer>> changedEntries_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

/**
 * Verify that MPT/XRP STAmounts are canonical in any ledger entries left after the
 * transaction applies.
 */
class ValidAmounts
{
    std::vector<SLE::const_pointer> afterEntries_;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;
};

/*
 * Verify that when an object with an associated pseudo-account is deleted,
 * its pseudo-account is also deleted.
 *
 * The reverse (pseudo-account deleted → object deleted) is enforced by
 * AccountRootsDeletedClean via getPseudoAccountFields().
 */
class ObjectHasPseudoAccount
{
public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&) const;

private:
    std::vector<SLE::const_pointer> deletedObjSles_;
};
// additional invariant checks can be declared above and then added to this
// tuple
/**
 * @brief Invariant: a beneficiary designation is well formed and paired with
 * its timestamp.
 *
 * The following checks are made for every transaction:
 *  - An account has a Beneficiary entry if and only if its AccountRoot carries
 *    sfLastInteraction.
 *  - The entry's Account is never equal to its Beneficiary, and TimeLock is
 *    neither zero nor above kMaxBeneficiaryTimeLock.
 *  - The entry's Account never changes after creation.
 *  - A Beneficiary entry is deleted only by BeneficiarySet.
 *  - sfLastInteraction never moves backwards.
 */
class ValidBeneficiary
{
    // <before, after>. before is unseated when the entry is being created.
    std::vector<std::pair<SLE::const_pointer, SLE::const_pointer>> entries_;

    // The accounts whose designation appeared or vanished this transaction, and
    // the accounts whose sfLastInteraction did, so the two sets can be compared.
    std::set<AccountID> designationAdded_;
    std::set<AccountID> designationRemoved_;
    std::set<AccountID> stampAdded_;
    std::set<AccountID> stampRemoved_;

    bool deleted_ = false;
    bool stampWentBackwards_ = false;
    bool keySettingsChanged_ = false;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    [[nodiscard]] bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

using InvariantChecks = std::tuple<
    TransactionFeeCheck,
    AccountRootsNotDeleted,
    AccountRootsDeletedClean,
    LedgerEntryTypesMatch,
    XRPBalanceChecks,
    XRPNotCreated,
    NoXRPTrustLines,
    NoDeepFreezeTrustLinesWithoutFreeze,
    TransfersNotFrozen,
    NoBadOffers,
    ValidContingentOffers,
    NoZeroEscrow,
    ValidPaymentChannel,
    ValidNewAccountRoot,
    ValidNFTokenPage,
    NFTokenCountTracking,
    ValidClawback,
    ValidMPTIssuance,
    ValidFirewall,
    ValidFirewallOutflow,
    ValidPermissionedDomain,
    ValidRepo,
    ValidPermissionedDEX,
    ValidBookDirectory,
    ValidAMM,
    NoModifiedUnmodifiableFields,
    ValidPseudoAccounts,
    ValidLoanBroker,
    ValidLoan,
    ValidLease,
    ValidVault,
    ValidVaultAccrual,
    ValidSubscription,
    ValidPerp,
    ValidVaultPositions,
    ValidConfidentialMPToken,
    ValidMPTBalanceChanges,
    ValidAmounts,
    ValidMPTTransfer,
    ObjectHasPseudoAccount,
    ValidTransactionProposal,
    ValidManifestEntry,
    SponsorshipOwnerCountsMatch,
    SponsorshipAccountCountMatchesField,
    ValidBeneficiary,
    ValidTokenIssuance,
    ValidBallot,
    ValidCouponSchedule,
    ValidPQPublicKey>;

/**
 * @brief get a tuple of all invariant checks
 *
 * @return std::tuple of instances that implement the required invariant check
 * methods
 *
 * @see xrpl::InvariantChecker_PROTOTYPE
 */
inline InvariantChecks
getInvariantChecks()
{
    return InvariantChecks{};
}

}  // namespace xrpl
