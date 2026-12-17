#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/tx/applySteps.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace xrpl {

class HashRouter;
class ServiceRegistry;

/**
 * Describes the pre-processing validity of a transaction.
 *
 * @see checkValidity, forceValidity
 */
enum class Validity {
    /**
     * Signature is bad. Didn't do local checks.
     */
    SigBad,
    /**
     * Signature is good, but local checks fail.
     */
    SigGoodOnly,
    /**
     * Signature and local checks are good / passed.
     */
    Valid,
};

/**
 * Checks transaction signature and local checks.
 *
 * A SetManifest with empty SigningPubKey and TxnSignature carries no account
 * signature. When OnChainManifests is enabled, its envelope must be the
 * canonical one for `networkID`, and the manifest's own signatures are
 * verified instead.
 *
 * @param router The hash router that caches the verdict
 * @param tx The transaction to check
 * @param rules The rules to check it under
 * @param networkID This server's network ID
 * @param pqKeyLedger The screening ledger, which resolves the UOV account
 *     references the transaction signs with: the open ledger for submit and
 *     for the server's own processing, the last validated ledger for a
 *     transaction from a peer and for the path that hands a transaction to
 *     the network without a reply. Without it (preflight2, which has no view)
 *     the references are checked for form only. A good verdict is cached only
 *     when every reference resolved, since a key id binds its key. A
 *     reference that does not resolve is not cached and does not make the
 *     signature bad: Transactor::checkSign returns terNO_PQ_KEY for it at
 *     apply, against the view the transaction is applied to.
 *
 * @return A `Validity` enum representing how valid the
 *     `STTx` is and, if not `Valid`, a reason string.
 *
 * @note Results are cached internally, so tests will not be
 *     repeated over repeated calls, unless cache expires.
 *
 * @return `std::pair`, where `.first` is the status, and
 *         `.second` is the reason if appropriate.
 *
 * @see Validity
 */
std::pair<Validity, std::string>
checkValidity(
    HashRouter& router,
    STTx const& tx,
    Rules const& rules,
    std::uint32_t networkID,
    std::shared_ptr<ReadView const> const& pqKeyLedger = nullptr);

/**
 * Whether a SigBad verdict on `tx` under `rules` holds under every later
 * rules, so that a caller may mark the transaction BAD in the HashRouter.
 *
 * It does not for a transaction with a role signature before fixCleanup3_4_0,
 * whose signing prefix changes with that amendment, nor for a transaction that
 * signs with a UOV reference before QuantumUOV, which may verify once
 * QuantumUOV is enabled, nor for one that signs with a Dilithium key before
 * Quantum, which may verify once Quantum is enabled.
 * Nor does it for one that signs with a Falcon key before QuantumFalcon.
 * Nor for one that signs with a SHRINCS key before QuantumShrincs.
 * Nor for one that signs with a SLH-DSA key before QuantumSphincs.
 * Nor for one that signs with an ML-DSA-65 key before QuantumMLDSA65.
 * Nor for one that signs with a secp256k1 or an ed25519 key once QuantumSunset is enabled.
 *
 * @param tx The transaction checkValidity refused.
 * @param rules The rules checkValidity was called with.
 * @return true when the transaction may be marked BAD.
 */
[[nodiscard]] bool
sigBadIsFinal(STTx const& tx, Rules const& rules);

/**
 * Whether the signature verdict for a transaction under a set of rules changes when featureQuantum
 * is enabled: the amendment is not enabled in the rules and a signature object of the transaction
 * has a Dilithium key. Such a verdict is not cached, so the transaction is judged again once the
 * amendment is enabled.
 *
 * @param tx The transaction.
 * @param rules The rules its signatures are checked under.
 * @return true when no verdict for the transaction under these rules may be cached.
 */
[[nodiscard]] bool
quantumGatesSignature(STTx const& tx, Rules const& rules);

/**
 * Whether the signature verdict for a transaction under a set of rules changes when
 * featureQuantumFalcon is enabled: the amendment is not enabled in the rules and a signature object
 * of the transaction has a Falcon key. Such a verdict is not cached, so the transaction is judged
 * again once the amendment is enabled.
 *
 * @param tx The transaction.
 * @param rules The rules its signatures are checked under.
 * @return true when no verdict for the transaction under these rules may be cached.
 */
[[nodiscard]] bool
falconGatesSignature(STTx const& tx, Rules const& rules);

/**
 * Whether the signature verdict for a transaction under a set of rules changes when
 * featureQuantumShrincs is enabled: the amendment is not enabled in the rules and a signing key of
 * the transaction, as pq::signsWithShrincs walks them, is a SHRINCS key. Such a verdict is not
 * cached, so the transaction is judged again once the amendment is enabled.
 *
 * @param tx The transaction.
 * @param rules The rules its signatures are checked under.
 * @return true when no verdict for the transaction under these rules may be cached.
 */
[[nodiscard]] bool
shrincsGatesSignature(STTx const& tx, Rules const& rules);

/**
 * Whether the signature verdict for a transaction under a set of rules changes when
 * featureQuantumSphincs is enabled: the amendment is not enabled in the rules and a signing key of
 * the transaction, as pq::signsWithSphincs walks them, is a SLH-DSA key. Such a verdict is not
 * cached, so the transaction is judged again once the amendment is enabled.
 *
 * @param tx The transaction.
 * @param rules The rules its signatures are checked under.
 * @return true when no verdict for the transaction under these rules may be cached.
 */
[[nodiscard]] bool
sphincsGatesSignature(STTx const& tx, Rules const& rules);

/**
 * Whether the signature verdict for a transaction under a set of rules changes when
 * featureQuantumMLDSA65 is enabled: the amendment is not enabled in the rules and a signing key of
 * the transaction, as pq::signsWithMLDSA65 walks them, is an ML-DSA-65 key. Such a verdict is not
 * cached, so the transaction is judged again once the amendment is enabled.
 *
 * @param tx The transaction.
 * @param rules The rules its signatures are checked under.
 * @return true when no verdict for the transaction under these rules may be cached.
 */
[[nodiscard]] bool
mldsa65GatesSignature(STTx const& tx, Rules const& rules);

/**
 * Whether featureQuantumSunset refuses a transaction under a set of rules: the amendment is
 * enabled in the rules and a signing key of the transaction, as pq::signsWithClassical walks
 * them, is a secp256k1 or an ed25519 key. No verdict for such a transaction is cached, so a good
 * verdict reached before the amendment is not read once it is enabled.
 *
 * @param tx The transaction.
 * @param rules The rules its signatures are checked under.
 * @return true when the rules retire a key type that the transaction signs with.
 */
[[nodiscard]] bool
sunsetGatesSignature(STTx const& tx, Rules const& rules);

/**
 * Sets the validity of a given transaction in the cache.
 *
 * @warning Use with extreme care.
 *
 * @note Can only raise the validity to a more valid state,
 *       and can not override anything cached bad.
 *
 * @see checkValidity, Validity
 */
void
forceValidity(HashRouter& router, UInt256 const& txid, Validity validity);

/**
 * Apply a transaction to an `OpenView`.
 *
 * This function is the canonical way to apply a transaction
 * to a ledger. It rolls the validation and application
 * steps into one function. To do the steps manually, the
 * correct calling order is:
 * @code
 * preflight -> preclaim -> doApply
 * @endcode
 * The result of one function must be passed to the next.
 * The `preflight` result can be safely cached and reused
 * asynchronously, but `preclaim` and `doApply` must be called
 * in the same thread and with the same view.
 *
 * @note Does not throw.
 *
 * For open ledgers, the `Transactor` will catch exceptions
 * and return `tefEXCEPTION`. For closed ledgers, the
 * `Transactor` will attempt to only charge a fee,
 * and return `tecFAILED_PROCESSING`.
 *
 * If the `Transactor` gets an exception while trying
 * to charge the fee, it will be caught and
 * turned into `tefEXCEPTION`.
 *
 * For network health, a `Transactor` makes its
 * best effort to at least charge a fee if the
 * ledger is closed.
 *
 * @param app The current running `Application`.
 * @param view The open ledger that the transaction
 *     will attempt to be applied to.
 * @param tx The transaction to be checked.
 * @param flags `ApplyFlags` describing processing options.
 * @param journal A journal.
 *
 * @see preflight, preclaim, doApply
 *
 * @return A pair with the `TER` and a `bool` indicating
 *         whether or not the transaction was applied.
 */
ApplyResult
apply(
    ServiceRegistry& registry,
    OpenView& view,
    STTx const& tx,
    ApplyFlags flags,
    beast::Journal journal);

/**
 * Enum class for return value from `applyTransaction`
 *
 * @see applyTransaction
 */
enum class ApplyTransactionResult {
    /**
     * Applied to this ledger
     */
    Success,
    /**
     * Should not be retried in this ledger
     */
    Fail,
    /**
     * Should be retried in this ledger
     */
    Retry,
};

/**
 * Transaction application helper
 *
 * Provides more detailed logging and decodes the
 * correct behavior based on the `TER` type
 *
 * @see ApplyTransactionResult
 */
ApplyTransactionResult
applyTransaction(
    ServiceRegistry& registry,
    OpenView& view,
    STTx const& tx,
    bool retryAssured,
    ApplyFlags flags,
    beast::Journal journal);

}  // namespace xrpl
