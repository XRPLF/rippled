#include <xrpl/tx/transactors/system/Batch.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAccount.h>  // IWYU pragma: keep
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/applySteps.h>

#include <boost/container/small_vector.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <flat_set>
#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

// A sorted set with inline storage for up to kMaxBatchTxCount keys. Because the
// inner transaction count is enforced during STTx construction, we should never
// exceed the inline storage during preflight, but if we do, it would be safe.
template <class Key>
using InlineSet =
    std::flat_set<Key, std::less<>, boost::container::small_vector<Key, kMaxBatchTxCount>>;

}  // namespace

/**
 * @brief Calculates the total base fee for a batch transaction.
 *
 * This function computes the required base fee for a batch transaction,
 * including the base fee for the batch itself, the sum of base fees for
 * all inner transactions, and additional fees for each batch signer.
 * It performs overflow checks and validates the structure of the batch
 * and its signers.
 *
 * @param view The ledger view providing fee and state information.
 * @param tx The batch transaction to calculate the fee for.
 * @return XRPAmount The total base fee required for the batch transaction,
 * or std::nullopt on failure (overflow, oversized arrays).
 */
std::optional<XRPAmount>
Batch::calculateBaseFeeImpl(ReadView const& view, STTx const& tx)
{
    XRPAmount const maxAmount{std::numeric_limits<XRPAmount::value_type>::max()};

    // batchBase: view.fees().base for batch processing + default base fee
    XRPAmount const baseFee = Transactor::calculateBaseFee(view, tx);

    // LCOV_EXCL_START
    if (baseFee > maxAmount - view.fees().base)
    {
        JLOG(debugLog().error()) << "BatchTrace: Base fee overflow detected.";
        return std::nullopt;
    }
    // LCOV_EXCL_STOP

    XRPAmount const batchBase = view.fees().base + baseFee;

    // Calculate the Inner Txn Fees. Inners are built and validated (count,
    // no nesting) at construction, so they are reused here directly.
    XRPAmount txnFees{0};
    for (auto const& stx : tx.getBatchTransactions())
    {
        auto const fee = xrpl::calculateBaseFee(view, *stx);
        if (!fee)
        {
            JLOG(debugLog().error())
                << "BatchTrace: base fee of inner transaction " << stx->getTransactionID()
                << " could not be computed: " << transToken(fee.error());
            return std::nullopt;
        }

        // LCOV_EXCL_START
        if (txnFees > maxAmount - *fee)
        {
            UNREACHABLE("XRPAmount overflow in txnFees calculation");
            JLOG(debugLog().error()) << "BatchTrace: XRPAmount overflow in txnFees calculation.";
            return std::nullopt;
        }
        // LCOV_EXCL_STOP
        txnFees += *fee;
    }

    // Calculate the Signers/BatchSigners Fees
    std::uint32_t signerCount = 0;
    if (tx.isFieldPresent(sfBatchSigners))
    {
        auto const& signers = tx.getFieldArray(sfBatchSigners);

        // LCOV_EXCL_START
        if (signers.size() > kMaxBatchSigners)
        {
            JLOG(debugLog().error()) << "BatchTrace: Batch Signers array exceeds max entries.";
            return std::nullopt;
        }
        // LCOV_EXCL_STOP

        for (STObject const& signer : signers)
        {
            if (signer.isFieldPresent(sfTxnSignature))
            {
                signerCount += 1;
            }
            else if (signer.isFieldPresent(sfSigners))
            {
                auto const& nestedSigners = signer.getFieldArray(sfSigners);
                // LCOV_EXCL_START
                if (nestedSigners.size() > STTx::kMaxMultiSigners)
                {
                    JLOG(debugLog().error())
                        << "BatchTrace: Nested Signers array exceeds max entries.";
                    return std::nullopt;
                }
                // LCOV_EXCL_STOP
                signerCount += nestedSigners.size();
            }
        }
    }

    // LCOV_EXCL_START
    if (signerCount > 0 && view.fees().base > maxAmount / signerCount)
    {
        JLOG(debugLog().error()) << "BatchTrace: XRPAmount overflow in signerCount calculation.";
        return std::nullopt;
    }
    // LCOV_EXCL_STOP

    XRPAmount const signerFees = signerCount * view.fees().base;

    // LCOV_EXCL_START
    if (signerFees > maxAmount - txnFees)
    {
        JLOG(debugLog().error()) << "BatchTrace: XRPAmount overflow in signerFees calculation.";
        return std::nullopt;
    }
    XRPAmount const innerFees = txnFees + signerFees;
    if (innerFees > maxAmount - batchBase)
    {
        JLOG(debugLog().error()) << "BatchTrace: XRPAmount overflow in total fee calculation.";
        return std::nullopt;
    }
    // LCOV_EXCL_STOP

    // 10 drops per batch signature + sum of inner tx fees + batchBase
    return innerFees + batchBase;
}

XRPAmount
Batch::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    if (auto const fee = calculateBaseFeeImpl(view, tx))
        return *fee;
    // The fee could not be computed, so return a placeholder the account can
    // pay; preclaim rejects the transaction with tecINSUFF_FEE.
    return view.fees().base;  // LCOV_EXCL_LINE
}

NotTEC
Batch::checkSeqProxy(ReadView const& view, STTx const& tx, beast::Journal j)
{
    if (auto const ret = Transactor::checkSeqProxy(view, tx, j))
        return ret;

    // In other modes, the batch can still apply the other inner transactions.
    // Check only in the open ledger. Inner transactions do not run there, so
    // batches in the same open ledger can use the same Sequence or Ticket.
    // When the ledger is built, the batches that lose must still pay the fee,
    // so they must not get a tef result there.
    if (!view.rules().enabled(fixCleanup3_5_0) || !view.open() || !tx.isFlag(tfAllOrNothing))
        return tesSUCCESS;

    // Reject an all-or-nothing batch if an inner transaction uses a Sequence or
    // Ticket that is already consumed. No earlier inner transaction can make it
    // valid, so the batch would always fail after the outer fee is charged.
    // Only tef results are final. A ter result (such as a future Sequence or
    // Ticket, or an account that does not exist yet) is not checked here,
    // because an earlier inner transaction can make it valid.
    auto const outerAccount = tx.getAccountID(sfAccount);
    auto const outerSeqProxy = tx.getSeqProxy();
    for (auto const& stx : tx.getBatchTransactions())
    {
        auto const seqProxy = stx->getSeqProxy();
        NotTEC ret = tesSUCCESS;
        // The outer transaction consumes its Sequence or Ticket first. Compare
        // only the values: if the outer uses Sequence N, an inner Ticket N
        // cannot exist now and cannot be created after the outer applies.
        if (stx->getAccountID(sfAccount) == outerAccount &&
            seqProxy.value() == outerSeqProxy.value())
        {
            ret = seqProxy.isSeq() ? tefPAST_SEQ : tefNO_TICKET;
        }
        else
        {
            ret = Transactor::checkSeqProxy(view, *stx, j);
        }

        if (isTefFailure(ret))
        {
            JLOG(j.debug()) << "BatchTrace[" << tx.getTransactionID() << "]: "
                            << "inner txn has a consumed Sequence or Ticket: " << transToken(ret)
                            << ". txID: " << stx->getTransactionID();
            return ret;
        }
    }

    return tesSUCCESS;
}

TER
Batch::preclaim(PreclaimContext const& ctx)
{
    if (!calculateBaseFeeImpl(ctx.view, ctx.tx))
        return tecINSUFF_FEE;  // LCOV_EXCL_LINE
    return tesSUCCESS;
}

std::uint32_t
Batch::getFlagsMask(PreflightContext const& ctx)
{
    return tfBatchMask;
}

/**
 * @brief Performs preflight validation checks for a Batch transaction.
 *
 * This function validates the structure and contents of a Batch transaction
 * before it is processed. It ensures that the Batch feature is enabled,
 * checks for valid flags, validates the number and uniqueness of inner
 * transactions, and enforces correct signing and fee requirements.
 *
 * The following validations are performed:
 * - The Batch feature must be enabled in the current rules.
 * - Only one of the mutually exclusive batch flags must be set.
 * - The batch must contain at least two and no more than the maximum allowed
 * inner transactions.
 * - Each inner transaction must:
 *   - Be wrapped in a RawTransaction object (with fixBatchV1_2).
 *   - Be unique within the batch.
 *   - Not itself be a Batch transaction.
 *   - Have the tfInnerBatchTxn flag set.
 *   - Not include a TxnSignature or Signers field.
 *   - Have an empty SigningPubKey.
 *   - Pass its own preflight checks.
 *   - Have a fee of zero.
 *   - Have either Sequence or TicketSequence set, but not both or neither.
 *   - Not duplicate Sequence or TicketSequence values for the same account (for
 * certain flags).
 * - Validates that all required inner transaction accounts are present in the
 * batch signers array, and that all batch signers are unique and not the outer
 * account.
 * - Verifies the batch signature if batch signers are present.
 *
 * @param ctx The PreflightContext containing the transaction and environment.
 * @return NotTEC Returns tesSUCCESS if all checks pass, or an appropriate error
 * code otherwise.
 */
NotTEC
Batch::preflight(PreflightContext const& ctx)
{
    auto const parentBatchId = ctx.tx.getTransactionID();
    auto const flags = ctx.tx.getFlags();

    if (std::popcount(flags & (tfAllOrNothing | tfOnlyOne | tfUntilFailure | tfIndependent)) != 1)
    {
        JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]:"
                            << "too many flags.";
        return temINVALID_FLAG;
    }

    if (ctx.tx.isFieldPresent(sfSponsorFlags))
    {
        if (isReserveSponsored(ctx.tx))
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]:"
                                << "spfSponsorReserve is not allowed on outer Batch.";
            return temINVALID_FLAG;
        }
    }

    auto const& rawTxns = ctx.tx.getFieldArray(sfRawTransactions);
    if (rawTxns.size() <= 1)
    {
        JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]:"
                            << "txns array must have at least 2 entries.";
        return temARRAY_EMPTY;
    }

    if (ctx.tx.isFieldPresent(sfBatchSigners) &&
        ctx.tx.getFieldArray(sfBatchSigners).size() > kMaxBatchSigners)
    {
        JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]:"
                            << "signers array exceeds " << kMaxBatchSigners << " entries.";
        return temARRAY_TOO_LARGE;
    }

    // Validation Inner Batch Txns
    auto const checkSignatureFields =
        [&parentBatchId, &j = ctx.j](
            STObject const& sig, UInt256 const& hash, char const* label = "") -> NotTEC {
        if (sig.isFieldPresent(sfTxnSignature))
        {
            JLOG(j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                            << "inner txn " << label << "cannot include TxnSignature. "
                            << "txID: " << hash;
            return temBAD_SIGNATURE;
        }

        if (sig.isFieldPresent(sfSigners))
        {
            JLOG(j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                            << "inner txn " << label << " cannot include Signers. "
                            << "txID: " << hash;
            return temBAD_SIGNER;
        }

        if (!sig.getFieldVL(sfSigningPubKey).empty())
        {
            JLOG(j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                            << "inner txn " << label << " SigningPubKey must be empty. "
                            << "txID: " << hash;
            return temBAD_REGKEY;
        }

        return tesSUCCESS;
    };

    InlineSet<std::pair<AccountID, std::uint32_t>> accountSeqTicket;
    InlineSet<UInt256> uniqueHashes;

    for (auto const& stxPtr : ctx.tx.getBatchTransactions())
    {
        STTx const& stx = *stxPtr;

        if (ctx.rules.enabled(fixBatchV1_2) && stx.getFName() != sfRawTransaction)
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]:"
                                << "txns array may contain only RawTransaction objects.";
            return temMALFORMED;
        }

        auto const hash = stx.getTransactionID();

        if (!uniqueHashes.emplace(hash).second)
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "duplicate Txn found. "
                                << "txID: " << hash;
            return temREDUNDANT;
        }

        auto const txType = stx.getFieldU16(sfTransactionType);
        // Pre-LendingProtocolV1_2: SAV and Lending transactions cannot be Batch inners.
        // Post-LendingProtocolV1_2: they continue through the normal Batch checks.
        bool const rejectedPreV12 = !ctx.rules.enabled(featureLendingProtocolV1_2) &&
            std::ranges::any_of(
                kDisabledTxTypes, [txType](auto const& disabled) { return txType == disabled; });
        if (rejectedPreV12)
            return temINVALID_INNER_BATCH;

        // A SetManifest carries no account signature, so no Batch account can
        // authorize it as an inner transaction.
        if (ctx.rules.enabled(featureOnChainManifests) && txType == ttMANIFEST_SET)
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "SetManifest cannot be an inner transaction. "
                                << "txID: " << hash;
            return temINVALID_INNER_BATCH;
        }

        if (!stx.isFlag(tfInnerBatchTxn))
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "inner txn must have the tfInnerBatchTxn flag. "
                                << "txID: " << hash;
            return temINVALID_FLAG;
        }

        if (auto const ret = checkSignatureFields(stx, hash))
            return ret;

        // Note that the CounterpartySignature is optional, and should not be
        // included, but if it is, ensure it doesn't contain a signature.
        if (stx.isFieldPresent(sfCounterpartySignature))
        {
            auto const counterpartySignature = stx.getFieldObject(sfCounterpartySignature);
            if (auto const ret =
                    checkSignatureFields(counterpartySignature, hash, "counterparty signature "))
            {
                return ret;
            }
        }
        if (stx.isFieldPresent(sfSponsorSignature))
        {
            auto const sponsorSignature = stx.getFieldObject(sfSponsorSignature);
            if (auto const ret = checkSignatureFields(sponsorSignature, hash, "sponsor signature "))
            {
                return ret;
            }
        }

        // Check that the Fee is native asset (XRP) and zero
        if (auto const fee = stx.getFieldAmount(sfFee); !fee.native() || fee.xrp() != beast::kZero)
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "inner txn must have a fee of 0. "
                                << "txID: " << hash;
            return temBAD_FEE;
        }

        // Disallow fee sponsorship on Batch inner txs
        if (stx.isFieldPresent(sfSponsor) && isFeeSponsored(stx))
            return temINVALID_FLAG;

        auto const innerAccount = stx.getAccountID(sfAccount);
        // TransactionProposalCreate preflights a proposed Batch with
        // TapDryRun | TapProposal so signature-presence checks are deferred
        // to collection time (On-Chain Cosigner spec §5.3.1.2). Inner
        // preflight used to pass only TapBatch, so those bits never reached
        // the inners: an unsigned account-reserve SponsorshipTransfer then
        // demanded sfSponsorSignature and the Create failed with
        // temINVALID_INNER_BATCH. Spec §6.1.1 names an inner Sponsor as a
        // collectable slot, so forward TapProposal/TapDryRun. Always OR in
        // TapBatch — PreflightContext with a parentBatchId requires it.
        // LoanSet already short-circuits on tfInnerBatchTxn; it is also in
        // kDisabledTxTypes, so it never reaches this call.
        ApplyFlags const innerFlags = TapBatch | (ctx.flags & (TapProposal | TapDryRun));
        if (auto const preflightResult =
                xrpl::preflight(ctx.registry, ctx.rules, parentBatchId, stx, innerFlags, ctx.j);
            !isTesSuccess(preflightResult.ter))
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "inner txn preflight failed: " << transHuman(preflightResult.ter)
                                << " "
                                << "txID: " << hash;
            return temINVALID_INNER_BATCH;
        }

        // Check that Sequence and TicketSequence are not both present
        if (stx.isFieldPresent(sfTicketSequence) && stx.getFieldU32(sfSequence) != 0)
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "inner txn must have exactly one of Sequence and "
                                   "TicketSequence. "
                                << "txID: " << hash;
            return temSEQ_AND_TICKET;
        }

        // Verify that either Sequence or TicketSequence is present
        if (!stx.isFieldPresent(sfTicketSequence) && stx.getFieldU32(sfSequence) == 0)
        {
            JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                << "inner txn must have either Sequence or "
                                   "TicketSequence. "
                                << "txID: " << hash;
            return temSEQ_AND_TICKET;
        }

        // Duplicate sequence and ticket checks. Note that sequences and tickets share a
        // single key space per account for purposes of this check.
        if ((flags & (tfAllOrNothing | tfUntilFailure)) != 0u)
        {
            if (auto const seq = stx.getSeqProxy();
                !accountSeqTicket.emplace(innerAccount, seq.value()).second)
            {
                JLOG(ctx.j.debug())
                    << "BatchTrace[" << parentBatchId << "]: "
                    << "duplicate " << (seq.isTicket() ? "ticket" : "sequence") << " found: "
                    << "txID: " << hash;
                return temREDUNDANT;
            }
        }
    }

    return tesSUCCESS;
}

NotTEC
Batch::preflightSigValidated(PreflightContext const& ctx)
{
    XRPL_ASSERT(
        ctx.tx.getTxnType() == ttBATCH, "xrpl::Batch::preflightSigValidated : batch transaction");

    // A proposed Batch is stored unsigned; its BatchSigners are collected
    // on-ledger afterward, so the signer-presence match belongs to submission
    // time, not proposal creation (On-Chain Cosigner spec §5.3.1.2).
    if ((ctx.flags & TapProposal) != 0)
        return tesSUCCESS;

    auto const parentBatchId = ctx.tx.getTransactionID();
    auto const outerAccount = ctx.tx.getAccountID(sfAccount);
    // Accounts that must sign the batch: each inner authorizer and counterparty
    // (excluding the outer account), sorted and de-duplicated to match against
    // the ascending, unique batch signers.
    std::vector<AccountID> requiredSigners;
    requiredSigners.reserve(kMaxBatchSigners);
    for (auto const& stxPtr : ctx.tx.getBatchTransactions())
    {
        STTx const& rb = *stxPtr;
        // A delegated inner is signed by the delegate, not the account holder,
        // so the delegate is the required signer when present.
        AccountID const authorizer = rb.getInitiator();

        // The outer account signs the batch itself, so it is never added to the
        // required signers.
        if (authorizer != outerAccount)
            requiredSigners.push_back(authorizer);
        // Some transactions have a Counterparty, who must also sign the
        // transaction if they are not the outer account
        if (auto const counterparty = rb[~sfCounterparty];
            counterparty && counterparty != outerAccount)
            requiredSigners.push_back(*counterparty);

        if (auto const sponsor = rb.at(~sfSponsor);
            sponsor && rb.isFieldPresent(sfSponsorSignature) && sponsor != outerAccount)
            requiredSigners.push_back(*sponsor);
    }
    std::ranges::sort(requiredSigners);
    auto const dupes = std::ranges::unique(requiredSigners);
    requiredSigners.erase(dupes.begin(), dupes.end());

    std::size_t numReqSignersMatched = 0;

    // Validation Batch Signers
    if (ctx.tx.isFieldPresent(sfBatchSigners))
    {
        STArray const& signers = ctx.tx.getFieldArray(sfBatchSigners);

        // Batch signers must match the required signers exactly. Both are
        // sorted, so each signer must be the next required signer. This also
        // rejects unsorted and duplicate signers, and the outer account, which
        // is never a required signer.
        for (auto const& signer : signers)
        {
            AccountID const signerAccount = signer.getAccountID(sfAccount);

            // An inner txn with a zero Delegate makes zero a required signer,
            // so the membership check alone does not reject a zero signer.
            if (signerAccount == beast::kZero)
            {
                JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                    << "signer cannot be the zero account.";
                return temBAD_SIGNER;
            }

            // A UOV form as the signer's key is left to the signer checks of
            // preclaim: the signature check before this one refuses it unless
            // it holds a good verdict.
            if (auto const ret =
                    xrpl::detail::preflightCheckCoSignerKeys(signer, ctx.rules, ctx.j, true))
                return ret;

            if (numReqSignersMatched >= requiredSigners.size() ||
                requiredSigners[numReqSignersMatched] != signerAccount)
            {
                JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                                    << "missing signer or extra signer provided: " << signerAccount;
                return temBAD_SIGNER;
            }
            ++numReqSignersMatched;
        }
    }

    // Every required signer must be matched. Also covers sfBatchSigners being
    // absent while inner txns require signers (numReqSignersMatched stays 0).
    if (numReqSignersMatched != requiredSigners.size())
    {
        JLOG(ctx.j.debug()) << "BatchTrace[" << parentBatchId << "]: "
                            << "invalid batch signers.";
        return temBAD_SIGNER;
    }

    return tesSUCCESS;
}

NotTEC
Batch::checkBatchSign(PreclaimContext const& ctx)
{
    STArray const& signers{ctx.tx.getFieldArray(sfBatchSigners)};
    for (auto const& signer : signers)
    {
        // Reuse the standard signer-authorization rules so the batch and
        // non-batch paths cannot drift. permitUncreatedAccount allows an inner
        // from an account that an earlier inner creates, which must be
        // authorized by its own master key.
        auto const idAccount = signer.getAccountID(sfAccount);
        if (auto const ret = Transactor::checkSign(
                ctx.view,
                ctx.flags,
                ctx.parentBatchId,
                idAccount,
                signer,
                ctx.j,
                /*permitUncreatedAccount=*/true);
            !isTesSuccess(ret))
            return ret;
    }
    return tesSUCCESS;
}

/**
 * @brief Checks the validity of signatures for a batch transaction.
 *
 * This method first verifies the standard transaction signature by calling
 * Transactor::checkSign. If the signature is not valid it returns the
 * corresponding error code.
 *
 * Next, it verifies the batch-specific signature requirements by calling
 * Batch::checkBatchSign. If this check fails, it also returns the
 * corresponding error code.
 *
 * If both checks succeed, the function returns tesSUCCESS.
 *
 * @param ctx The PreclaimContext containing transaction and environment data.
 * @return NotTEC Returns tesSUCCESS if all signature checks pass, or an error
 * code otherwise.
 */
NotTEC
Batch::checkSign(PreclaimContext const& ctx)
{
    if (auto ret = Transactor::checkSign(ctx); !isTesSuccess(ret))
        return ret;

    if (ctx.tx.isFieldPresent(sfBatchSigners))
    {
        if (auto ret = checkBatchSign(ctx); !isTesSuccess(ret))
            return ret;
    }

    return tesSUCCESS;
}

/**
 * @brief Applies the outer batch transaction.
 *
 * This method is responsible for applying the outer batch transaction.
 * The inner transactions within the batch are applied separately in the
 * `applyBatchTransactions` method after the outer transaction is processed.
 *
 * @return TER Returns tesSUCCESS to indicate successful application of the
 * outer batch transaction.
 */
TER
Batch::doApply()
{
    return tesSUCCESS;
}

void
Batch::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
Batch::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

}  // namespace xrpl
