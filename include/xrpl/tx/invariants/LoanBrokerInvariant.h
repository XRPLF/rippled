#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>
#include <map>
#include <vector>

namespace xrpl {

/**
 * @brief Invariants: Loan brokers are internally consistent
 *
 * 1. If `LoanBroker.OwnerCount = 0` the `DirectoryNode` will have at most one
 *    node (the root), which will only hold entries for `RippleState` or
 * `MPToken` objects.
 * 2. Under featureLendingProtocolV1_1, an `ltLOAN_BROKER` may only be deleted
 *    by a `ttLOAN_BROKER_DELETE` transaction, and only when its pre-state
 *    `OwnerCount` is zero and its pre-state `DebtTotal` rounds to zero at the
 *    vault's `AssetsTotal` scale, as `LoanBrokerDelete::preclaim` requires.
 * 3. At most one `ltLOAN_BROKER` may be deleted in a single transaction.
 * 4. Under fixLendingProtocolV1_2:
 *    - a LoanBroker's `OwnerCount` changes by exactly the number of its Loans
 *      the transaction created less the number it deleted
 *    - on a FixedPrecision vault, a LoanBroker's `DebtTotal` changes by exactly
 *      the change in `PrincipalOutstanding` of its Loans the transaction
 *      touched (a created Loan counts 0 before, a deleted one 0 after)
 *    - on a FixedPrecision vault, after a `LoanSet`, or a `LoanBrokerSet` that
 *      changes `DebtMaximum`, a non-zero `DebtMaximum` is not below `DebtTotal`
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
    // What the transaction did to the Loans of a LoanBroker.
    struct LoanChanges
    {
        // The sum of the change (after less before) in PrincipalOutstanding. A created Loan
        // counts 0 before and a deleted one 0 after.
        Number principalDelta = 0;
        std::int32_t created = 0;
        std::int32_t deleted = 0;
    };
    // Key is the brokerID.
    std::map<UInt256, LoanChanges> loans_;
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

    static bool
    goodZeroDirectory(ReadView const& view, SLE::ConstRef dir, beast::Journal const& j);

    /**
     * @brief The fixLendingProtocolV1_2 bookkeeping checks for one LoanBroker.
     *
     * @param before The LoanBroker before the transaction, or nullptr if the transaction created
     * it.
     * @param after The LoanBroker after the transaction.
     * @param vault The LoanBroker's Vault.
     */
    [[nodiscard]] bool
    finalizeBookkeeping(
        STTx const& tx,
        UInt256 const& brokerID,
        SLE::const_pointer const& before,
        SLE const& after,
        SLE::ConstRef vault,
        beast::Journal const& j) const;

public:
    void
    visitEntry(bool, SLE::ConstRef, SLE::ConstRef);

    bool
    finalize(STTx const&, TER const, XRPAmount const, ReadView const&, beast::Journal const&);
};

}  // namespace xrpl
