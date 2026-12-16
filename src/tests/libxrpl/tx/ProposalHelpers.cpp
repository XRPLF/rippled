#include <xrpl/ledger/helpers/ProposalHelpers.h>

#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <utility>

namespace xrpl::test {

namespace {

// A bare STObject carrying only sfTransactionType. isValidProposalTxnType accepts an
// STObject (not an STTx) precisely so that this file's defense-in-depth
// checks can be tested without the surrounding STTx format validation.
inline STObject
txOfType(std::uint16_t txType)
{
    STObject tx(sfGeneric);
    tx.setFieldU16(sfTransactionType, txType);
    return tx;
}

// A bare Batch STObject wrapping the given inner transaction as its single
// sfRawTransactions entry.
inline STObject
batchWrapping(STObject inner)
{
    STArray rawTxns(sfRawTransactions);
    rawTxns.push_back(std::move(inner));

    STObject batch(sfGeneric);
    batch.setFieldU16(sfTransactionType, ttBATCH);
    batch.setFieldArray(sfRawTransactions, rawTxns);
    return batch;
}

}  // namespace

// The happy path — an ordinary Payment is independently submittable.
TEST(ProposalHelpers, plain_payment_is_valid)
{
    EXPECT_TRUE(proposal::isValidProposalTxnType(txOfType(ttPAYMENT)));
}

// No TransactionType at all. STTx construction rejects this first, but the
// helper takes any STObject, so it must return false rather than throw.
TEST(ProposalHelpers, typeless_object_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(STObject{sfGeneric}));
}

// A nested TransactionProposalCreate. In practice STTx construction rejects
// this earlier (the payload lacks TransactionProposalCreate's own template
// fields), but the defense here re-checks that guard so the two cannot
// drift apart.
TEST(ProposalHelpers, nested_proposal_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(txOfType(ttTRANSACTION_PROPOSAL_CREATE)));
}

// Any pseudo-transaction — see STTx::isPseudoTx. Also normally caught earlier
// by STTx construction / preflight0.
TEST(ProposalHelpers, pseudo_tx_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(txOfType(ttAMENDMENT)));
    EXPECT_FALSE(proposal::isValidProposalTxnType(txOfType(ttFEE)));
    EXPECT_FALSE(proposal::isValidProposalTxnType(txOfType(ttUNL_MODIFY)));
}

// A SetManifest has no account signature, so no account can propose it.
TEST(ProposalHelpers, set_manifest_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(txOfType(ttMANIFEST_SET)));
}

// tfInnerBatchTxn marks a transaction as an inner leg of an enclosing Batch,
// so it must never stand on its own as a proposed transaction. preflight0
// rejects the standalone case with temINVALID_INNER_BATCH before we get
// here; the guard is re-checked so the two cannot drift apart.
TEST(ProposalHelpers, inner_batch_flag_is_rejected)
{
    STObject tx = txOfType(ttPAYMENT);
    tx.setFieldU32(sfFlags, tfInnerBatchTxn);
    EXPECT_FALSE(proposal::isValidProposalTxnType(tx));
}

// A Flags value that is present but does not include tfInnerBatchTxn must
// not be rejected — the check is bit-specific, not "any flag present".
TEST(ProposalHelpers, other_flags_are_accepted)
{
    STObject tx = txOfType(ttPAYMENT);
    tx.setFieldU32(sfFlags, tfFullyCanonicalSig);
    EXPECT_TRUE(proposal::isValidProposalTxnType(tx));
}

// A Batch wrapping a plain inner is fine — the loop is only there to catch
// specifically forbidden inner types.
TEST(ProposalHelpers, batch_with_plain_inner_is_valid)
{
    EXPECT_TRUE(proposal::isValidProposalTxnType(batchWrapping(txOfType(ttPAYMENT))));
}

// A Batch whose inner is itself a proposal must be rejected.
TEST(ProposalHelpers, batch_with_nested_proposal_inner_is_rejected)
{
    EXPECT_FALSE(
        proposal::isValidProposalTxnType(batchWrapping(txOfType(ttTRANSACTION_PROPOSAL_CREATE))));
}

// A Batch whose inner is a pseudo-transaction must be rejected.
TEST(ProposalHelpers, batch_with_pseudo_inner_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(batchWrapping(txOfType(ttAMENDMENT))));
}

// A Batch whose inner is a SetManifest must be rejected: a SetManifest
// carries no account signature, so no account can propose it for cosigning.
TEST(ProposalHelpers, batch_with_set_manifest_inner_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(batchWrapping(txOfType(ttMANIFEST_SET))));
}

// A Batch whose inner is itself a Batch must be rejected: STTx construction
// forbids a nested Batch, so a proposal must not hold one either.
TEST(ProposalHelpers, batch_with_batch_inner_is_rejected)
{
    EXPECT_FALSE(proposal::isValidProposalTxnType(batchWrapping(txOfType(ttBATCH))));
}

// A Batch with no sfRawTransactions field skips the inner-loop entirely.
// Not something the transactor would ever emit, but the branch exists in the
// helper (the field is optional at the STObject level) and should hold.
TEST(ProposalHelpers, batch_without_raw_transactions_is_valid)
{
    EXPECT_TRUE(proposal::isValidProposalTxnType(txOfType(ttBATCH)));
}

}  // namespace xrpl::test
