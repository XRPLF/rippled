#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/WrappedSink.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Permissions.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/invariants/InvariantRunner.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace xrpl {

/**
 * State information when preflighting a tx.
 */
struct PreflightContext
{
public:
    std::reference_wrapper<ServiceRegistry> registry;
    STTx const& tx;
    Rules const rules;
    ApplyFlags flags;
    std::optional<UInt256 const> parentBatchId;
    beast::Journal const j;

    PreflightContext(
        ServiceRegistry& registry,
        STTx const& tx,
        UInt256 parentBatchId,
        Rules rules,
        ApplyFlags flags,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : registry(registry)
        , tx(tx)
        , rules(std::move(rules))
        , flags(flags)
        , parentBatchId(parentBatchId)
        , j(j)
    {
        XRPL_ASSERT((flags & TapBatch) == TapBatch, "Batch apply flag should be set");
        XRPL_ASSERT_IF(
            (flags & TapProposal) != TapNone,
            (flags & TapDryRun) != TapNone,
            "xrpl::PreflightContext : proposal preflight implies dry run");
    }

    PreflightContext(
        ServiceRegistry& registry,
        STTx const& tx,
        Rules rules,
        ApplyFlags flags,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : registry(registry), tx(tx), rules(std::move(rules)), flags(flags), j(j)
    {
        XRPL_ASSERT((flags & TapBatch) == 0, "Batch apply flag should not be set");
        XRPL_ASSERT_IF(
            (flags & TapProposal) != TapNone,
            (flags & TapDryRun) != TapNone,
            "xrpl::PreflightContext : proposal preflight implies dry run");
    }

    PreflightContext&
    operator=(PreflightContext const&) = delete;
};

/**
 * State information when determining if a tx is likely to claim a fee.
 */
struct PreclaimContext
{
public:
    std::reference_wrapper<ServiceRegistry> registry;
    ReadView const& view;
    TER preflightResult;
    ApplyFlags flags;
    STTx const& tx;
    std::optional<UInt256 const> const parentBatchId;
    beast::Journal const j;

    PreclaimContext(
        ServiceRegistry& registry,
        ReadView const& view,
        TER preflightResult,
        STTx const& tx,
        ApplyFlags flags,
        std::optional<UInt256> parentBatchId,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : registry(registry)
        , view(view)
        , preflightResult(preflightResult)
        , flags(flags)
        , tx(tx)
        , parentBatchId(parentBatchId)
        , j(j)
    {
        XRPL_ASSERT(
            parentBatchId.has_value() == ((flags & TapBatch) == TapBatch),
            "Parent Batch ID should be set if batch apply flag is set");
    }

    PreclaimContext(
        ServiceRegistry& registry,
        ReadView const& view,
        TER preflightResult,
        STTx const& tx,
        ApplyFlags flags,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : PreclaimContext(registry, view, preflightResult, tx, flags, std::nullopt, j)
    {
        XRPL_ASSERT((flags & TapBatch) == 0, "Batch apply flag should not be set");
    }

    PreclaimContext&
    operator=(PreclaimContext const&) = delete;
};

class TxConsequences;
struct PreflightResult;
// Needed for preflight specialization
class Change;

enum class FeePayerType {
    Account,
    Delegate,
    SponsorCoSigned,
    SponsorPreFunded,
};

struct FeePayer
{
    AccountID id;
    Keylet keylet;
    SF_AMOUNT const& balanceField;
    FeePayerType type{FeePayerType::Account};
};

class Transactor : public TxInvariantCheck
{
protected:
    ApplyContext& ctx_;
    beast::WrappedSink sink_;
    beast::Journal const j_;

    AccountID const accountID_;
    XRPAmount preFeeBalance_{};  // Balance before fees.

public:
    ~Transactor() override = default;
    Transactor(Transactor const&) = delete;
    Transactor&
    operator=(Transactor const&) = delete;

    enum class ConsequencesFactoryType { Normal, Blocker, Custom };

    /**
     * Process the transaction.
     */
    ApplyResult
    operator()();

    ApplyView&
    view()
    {
        return ctx_.view();
    }

    [[nodiscard]] ApplyView const&
    view() const
    {
        return ctx_.view();
    }

    /**
     * Which invariant layers to check.
     *
     * Full runs the protocol invariants plus the transaction-specific
     * check.  This is always the scope of the initial pass, even when the
     * tentative TER is a tec: a bug or exploit could still mutate ledger
     * state, so transaction-specific invariants must run for failed
     * transactions too.
     *
     * ProtocolOnly runs only the protocol invariants and is used
     * exclusively for the second invariant pass that follows a
     * fee-claim reset — specifically, the reset that resetToFeeClaim
     * performs when the initial invariant pass returns
     * tecINVARIANT_FAILED or the metadata is too large to record, rolling
     * the transaction's effects back to a fee-claim-only state.  In that
     * reduced state the
     * transaction-specific post-conditions no longer apply, but the
     * protocol invariants must still hold against the fee claim itself.
     * ProtocolOnly is not intended for other context discards (e.g. the
     * reset used to handle tecOVERSIZE/tecKILLED/etc. in
     * processPersistentChanges, or the ctx_.discard() done under
     * TapFailHard); those paths do not re-run invariants at all.
     */
    enum class InvariantScope { Full, ProtocolOnly };

    /**
     * Check all invariants for the current transaction.
     *
     * Delegates to the free xrpl::checkInvariants runner.  When @p scope is
     * InvariantScope::Full, this transactor is passed so both layers
     * share a single walk of the modified ledger entries.  A failure in
     * either layer fails the transaction the same way: tecINVARIANT_FAILED
     * on the first pass, which the caller may respond to by rolling the
     * transaction back to a fee-claim state and re-invoking this with
     * InvariantScope::ProtocolOnly; a failure on that post-reset pass
     * escalates to tefINVARIANT_FAILED.
     *
     * @param result  the tentative TER from transaction processing.
     * @param fee     the fee consumed by the transaction.
     * @param scope   which invariant layers to check.
     *
     * @return the final TER after all invariant checks.
     */
    [[nodiscard]] TER
    checkInvariants(TER result, XRPAmount fee, InvariantScope scope);

    /**
     * Checks that the transaction's signer may sign for its account in @p view: the account's
     * master key, regular key or signer list, or those of a delegate the account permits.
     *
     * A co-signing sponsor is checked the same way. Other co-signers, such as the `BatchSigners` of
     * a `Batch` or the counterparty of a `LoanSet`, are not checked.
     *
     * Signatures are not verified; `STTx::checkSign` does that.
     *
     * @return tesSUCCESS if the signer is authorized, otherwise why not.
     */
    static NotTEC
    checkSignerAuthorization(ReadView const& view, STTx const& tx, beast::Journal j);

    /////////////////////////////////////////////////////
    /*
    These static functions are called from invoke_preclaim<Tx>
    using name hiding to accomplish compile-time polymorphism,
    so derived classes can override for different or extra
    functionality. Use with care, as these are not really
    virtual and so don't have the compiler-time protection that
    comes with it.
    */

    static NotTEC
    checkSeqProxy(ReadView const& view, STTx const& tx, beast::Journal j);

    static NotTEC
    checkPriorTxAndLastLedger(PreclaimContext const& ctx);

    static TER
    checkFee(PreclaimContext const& ctx, XRPAmount baseFee);

    /**
     * Check that the transaction's signers may sign for its accounts.
     *
     * The UOV account references the transaction signs with are resolved
     * and verified here, against ctx.view: checkValidity cannot verify them
     * without a ledger. The other signatures are verified by checkValidity
     * before this is called.
     *
     * @param ctx The preclaim context.
     * @return terNO_PQ_KEY when a reference has no PQPublicKey entry,
     *         tefBAD_SIGNATURE when a reference's signature does not verify,
     *         otherwise the result of the signer checks.
     */
    static NotTEC
    checkSign(PreclaimContext const& ctx);

    /**
     * The AccountID that a SigningPubKey stands for.
     *
     * @param key The SigningPubKey.
     * @param rules The rules in force.
     * @return The AccountID of a key of an enabled type, or the key id of a
     *         UOV account reference while UOV is enabled; std::nullopt for
     *         any other bytes, the UOV key form included.
     */
    [[nodiscard]] static std::optional<AccountID>
    signingKeyAccountID(Slice const& key, Rules const& rules);

    // Returns the fee in fee units, not scaled for load.
    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

    // Returns the base fee plus extra base fee units, not scaled for load.
    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx, std::uint32_t extraBaseFeeMultiplier);

    // Exposed for invariant checks (e.g. ValidVault) that need to know which
    // ledger entry actually pays a transaction's fee, distinguishing an
    // ordinary sender, a delegate, and pre-funded vs. co-signed fee
    // sponsorship.
    static FeePayer
    getFeePayer(ReadView const& view, STTx const& tx);

    /* Do NOT define an invokePreflight function in a derived class.
       Instead, define:

        // Optional if the transaction is gated on an amendment that
        // isn't specified in transactions.macro
        static bool
        checkExtraFeatures(PreflightContext const& ctx);

        // Optional if the transaction uses any flags other than tfUniversal
        static std::uint32_t
        getFlagsMask(PreflightContext const& ctx);

        // Required, even if it just returns tesSUCCESS.
        static NotTEC
        preflight(PreflightContext const& ctx);

        // Optional, rarely needed, if the transaction does any expensive
        // checks after the signature is verified.
        static NotTEC preflightSigValidated(PreflightContext const& ctx);

       * Do not try to call preflight1 or preflight2 directly.
       * Do not check whether relevant amendments are enabled in preflight.
         Instead, define checkExtraFeatures.
       * Do not check flags in preflight. Instead, define getFlagsMask.
    */
    template <class T>
    static NotTEC
    invokePreflight(PreflightContext const& ctx);

    static TER
    preclaim(PreclaimContext const& ctx)
    {
        // Most transactors do nothing
        // after checkSeq/Fee/Sign.
        return tesSUCCESS;
    }

    /**
     * This function can be overridden to introduce additional semantic constraints beyond the
     * granular template validation for granular permissions. It is called by the base
     * invokeCheckPermission method only after the transaction has successfully passed
     * checkGranularSandbox.
     */
    static NotTEC
    checkGranularSemantics(
        ReadView const& view,
        STTx const& tx,
        std::unordered_set<GranularPermissionType> const& heldGranularPermissions)
    {
        return tesSUCCESS;
    }

    /**
     * Checks whether the transaction is authorized to be executed by the delegated account.
     * This function enforces the strict permission check hierarchy. It is explicitly
     * designed NOT to be overridden. Derived transactors must instead implement
     * checkGranularSemantics to add custom validation logic for granular permissions.
     *
     * The evaluation proceeds as follows:
     * - If transaction-level permission is granted, the function immediately returns tesSUCCESS.
     * - If transaction-level permission is not granted, the function checks whether the transaction
     * matches the granular permission template defined in permissions.macro. If it does, it then
     * calls checkGranularSemantics to perform any additional, fine-grained validation.
     *
     */
    template <class T>
    static NotTEC
    invokeCheckPermission(ReadView const& view, STTx const& tx)
    {
        // heldGranularPermissions is passed by reference into checkPermission.
        // It is populated with the sender’s granular permissions only when the sender
        // lacks tx-level permission but has granular permissions that satisfy the
        // granular permission template.
        //
        // - result is terNO_DELEGATE_PERMISSION: return immediately.
        // - result is tesSUCCESS and heldGranularPermissions is empty: tx-level permission was
        // granted, so we returned success before populating it.
        // - result is tesSUCCESS and heldGranularPermissions is not empty: tx-level permission was
        // not granted, but the held granular permissions passed checkGranularSandbox, so we proceed
        // to checkGranularSemantics.
        //
        // WARNING: Do not simplify checkPermission to return only
        // heldGranularPermissions or the ter code. Both the result and the
        // populated set are required to enforce the strict permission hierarchy
        // described above.
        std::unordered_set<GranularPermissionType> heldGranularPermissions;
        if (NotTEC const result = checkPermission(view, tx, heldGranularPermissions);
            !isTesSuccess(result) || heldGranularPermissions.empty())
        {
            return result;
        }

        return T::checkGranularSemantics(view, tx, heldGranularPermissions);
    }

    static NotTEC
    checkSponsor(ReadView const& view, STTx const& tx);

    /////////////////////////////////////////////////////

    // Interface used by AccountDelete
    /**
     * This method removes one Ticket ledger-object from the ledger. AccountDelete uses it to
     * clean up Ticket objects en masse.
     *
     * This method reduces the TicketCount and the OwnerCount of the Owner AccountRoot object. If
     * a TransactionProposal reserved this Ticket, that proposal is deleted as well: once the
     * Ticket is gone, its proposed transaction can never be applied (tefNO_TICKET).
     *
     * @param view         the apply view for making changes.
     * @param account      the account which owns the Ticket object.
     * @param ticketIndex  ticketIndex is used to construct the ledger-entry ID of Ticket object.
     * @param j            the journal reference used to log messages.
     *
     * @return the final TER after all invariant checks. `tefBAD_LEDGER` is returned if Ticket,
     * Owner AccountRoot is not found in the apply-view ledger.
     */
    static TER
    ticketDelete(
        ApplyView& view,
        AccountID const& account,
        UInt256 const& ticketIndex,
        beast::Journal j);

protected:
    TER
    apply();

    explicit Transactor(ApplyContext& ctx);

    virtual void
    preCompute();

    virtual TER
    doApply() = 0;

    /**
     * Inspect a single ledger entry modified by this transaction.
     *
     * Called once for every SLE created, modified, or deleted by the
     * transaction, before finalizeInvariants.  Implementations should
     * accumulate whatever state they need to verify transaction-specific
     * post-conditions.
     *
     * @param isDelete  true if the entry was erased from the ledger.
     * @param before    the entry's state before the transaction (nullptr
     *                  for newly created entries).
     * @param after     the entry's state as supplied by the apply logic
     *                  for this transaction. For deletions, this is the
     *                  SLE being erased and is not guaranteed to be null;
     *                  callers must use isDelete rather than after == nullptr
     *                  to detect deletions.
     */
    virtual void
    visitInvariantEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after) = 0;

    /**
     * Check transaction-specific post-conditions after all entries have
     * been visited.
     *
     * Called once after every modified ledger entry has been passed to
     * visitInvariantEntry.  Returns true if all transaction-specific
     * invariants hold, or false to fail the transaction with
     * tecINVARIANT_FAILED.
     *
     * @param tx    the transaction being applied.
     * @param result the tentative TER result so far.
     * @param fee   the fee consumed by the transaction.
     * @param view  read-only view of the ledger after the transaction.
     * @param j     journal for logging invariant failures.
     *
     * @return true if all invariants pass; false otherwise.
     */
    [[nodiscard]] virtual bool
    finalizeInvariants(
        STTx const& tx,
        TER result,
        XRPAmount fee,
        ReadView const& view,
        beast::Journal const& j) = 0;

    /**
     * Compute the minimum fee required to process a transaction
     * with a given baseFee based on the current server load.
     *
     * @param registry The service registry.
     * @param baseFee The base fee of a candidate transaction
     * @see xrpl::calculateBaseFee
     * @param fees Fee settings from the current ledger
     * @param flags Transaction processing fees
     */
    static XRPAmount
    minimumFee(ServiceRegistry& registry, XRPAmount baseFee, Fees const& fees, ApplyFlags flags);

    // Returns the fee in fee units, not scaled for load.
    static XRPAmount
    calculateOwnerReserveFee(ReadView const& view, STTx const& tx);

    static NotTEC
    checkSign(
        ReadView const& view,
        ApplyFlags flags,
        std::optional<UInt256 const> const& parentBatchId,
        AccountID const& idAccount,
        STObject const& sigObject,
        beast::Journal const j,
        // A batch may carry an inner from an account that an earlier inner
        // creates, so the signer account need not exist yet; when it does not,
        // only its own master key may authorize it. Normal transactions require
        // the account to already exist.
        bool permitUncreatedAccount = false);

    // Base class always returns true
    static bool
    checkExtraFeatures(PreflightContext const& ctx);

    // Base class always returns tfUniversalMask
    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

    // Base class always returns tesSUCCESS
    static NotTEC
    preflightSigValidated(PreflightContext const& ctx);

    static bool
    validDataLength(std::optional<Slice> const& slice, std::size_t maxLength);

    template <class T>
    static bool
    validNumericRange(std::optional<T> value, T max, T min = T{});

    template <class T, class Unit>
    static bool
    validNumericRange(
        std::optional<T> value,
        unit::ValueUnit<Unit, T> max,
        unit::ValueUnit<Unit, T> min = unit::ValueUnit<Unit, T>{});

    /**
     * Minimum will usually be zero.
     */
    template <class T>
    static bool
    validNumericMinimum(std::optional<T> value, T min = T{});

    /**
     * Minimum will usually be zero.
     */
    template <class T, class Unit>
    static bool
    validNumericMinimum(
        std::optional<T> value,
        unit::ValueUnit<Unit, T> min = unit::ValueUnit<Unit, T>{});

    // Signature-authorization helpers. protected so the Batch transactor can
    // reuse them when validating each BatchSigner in Batch::checkBatchSign.
    static NotTEC
    checkSingleSign(
        ReadView const& view,
        AccountID const& idSigner,
        AccountID const& idAccount,
        SLE::const_pointer sleAccount,
        beast::Journal const j);

    static NotTEC
    checkMultiSign(
        ReadView const& view,
        ApplyFlags flags,
        AccountID const& id,
        STObject const& sigObject,
        beast::Journal const j);

private:
    static NotTEC
    checkPermission(
        ReadView const& view,
        STTx const& tx,
        std::unordered_set<GranularPermissionType>& heldGranularPermissions);

    std::pair<TER, XRPAmount>
    reset(XRPAmount fee);

    /**
     * Roll the transaction's effects back to a fee claim for `result` and
     * re-check the protocol invariants against it.
     *
     * This is the reset referenced by InvariantScope::ProtocolOnly. The
     * transaction's effects are gone, so only the protocol invariants are
     * re-run, and a failure excludes the claim from the ledger.
     *
     * @param result the tec result to record for the fee claim.
     * @param fee    the fee the transaction specified.
     *
     * @return `result` and the fee actually charged when the claim stands;
     *         tefINTERNAL when the fee could not be charged;
     *         tefINVARIANT_FAILED when the claim breaks a protocol invariant.
     */
    std::pair<TER, XRPAmount>
    resetToFeeClaim(TER result, XRPAmount fee);

    TER
    consumeSeqProxy(SLE::pointer const& sleAccount);
    TER
    payFee();

    std::tuple<TER, XRPAmount, bool>
    processPersistentChanges(TER result, XRPAmount fee);

    void trapTransaction(UInt256) const;

    /**
     * Performs early sanity checks on the account and fee fields.
     *
     * (And passes flagMask to preflight0)
     *
     * Do not try to call preflight1 from preflight() in derived classes. See
     * the description of invokePreflight for details.
     */
    static NotTEC
    preflight1(PreflightContext const& ctx, std::uint32_t flagMask);

    /**
     * Checks whether the signature appears valid
     *
     * Do not try to call preflight2 from preflight() in derived classes. See
     * the description of invokePreflight for details.
     */
    static NotTEC
    preflight2(PreflightContext const& ctx);

    /**
     * Universal validations
     * - Valid MPTAmount and XRPAmount
     *
     *  Do not try to call preflightUniversal from preflight() in derived classes. See
     *  the description of invokePreflight for details.
     */
    static NotTEC
    preflightUniversal(PreflightContext const& ctx);

    /**
     * Bridges the two-phase TxInvariantCheck interface to this transactor's
     * visitInvariantEntry/finalizeInvariants hooks.  Declared private (rather
     * than protected, like the hooks they forward to) so that neither this
     * transactor nor any subclass can call them directly through a
     * Transactor& — only through the TxInvariantCheck& that the free
     * xrpl::checkInvariants runner holds, which is where the two-phase
     * ordering is enforced.
     */
    void
    visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after) final
    {
        visitInvariantEntry(isDelete, before, after);
    }

    [[nodiscard]] bool
    finalize(
        STTx const& tx,
        TER result,
        XRPAmount fee,
        ReadView const& view,
        beast::Journal const& j) final
    {
        return finalizeInvariants(tx, result, fee, view, j);
    }
};

inline bool
Transactor::checkExtraFeatures(PreflightContext const& ctx)
{
    return true;
}

/**
 * Performs early sanity checks on the txid and flags
 */
NotTEC
preflight0(PreflightContext const& ctx, std::uint32_t flagMask);

namespace detail {

/**
 * Checks the validity of the transactor signing keys.
 *
 * Normally called from preflight1 with ctx.tx.
 */
NotTEC
preflightCheckSigningKeys(
    STObject const& sigObject,
    Rules const& rules,
    beast::Journal j,
    bool innerSigObject = false);

/**
 * Checks the signing keys of the signature object of a co-signer: a sponsor
 * or a batch signer.
 *
 * As preflightCheckSigningKeys, but a UOV reference or key form as the single
 * signing key is not refused here: the signature check and the signer checks
 * decide on it.
 *
 * @param sigObject The object that holds sfSigningPubKey and sfSigners.
 * @param rules The rules in force.
 * @param j The journal.
 * @param innerSigObject Whether the object is inside the transaction.
 * @return temBAD_SIGNATURE for a key that is refused, else tesSUCCESS.
 */
NotTEC
preflightCheckCoSignerKeys(
    STObject const& sigObject,
    Rules const& rules,
    beast::Journal j,
    bool innerSigObject);

/**
 * Checks the special signing key state needed for simulation
 *
 * Normally called from preflight2 with ctx.tx.
 */
std::optional<NotTEC>
preflightCheckSimulateKeys(ApplyFlags flags, STObject const& sigObject, beast::Journal j);
}  // namespace detail

// Defined in Change.cpp
template <>
NotTEC
Transactor::invokePreflight<Change>(PreflightContext const& ctx);

template <class T>
NotTEC
Transactor::invokePreflight(PreflightContext const& ctx)
{
    // Using this lookup does NOT require checking the fixDelegateV1_1. The data
    // exists regardless of whether it is enabled.
    auto const feature = Permission::getInstance().getTxFeature(ctx.tx.getTxnType());

    if (feature && !ctx.rules.enabled(*feature))
        return temDISABLED;

    if (!T::checkExtraFeatures(ctx))
        return temDISABLED;

    if (auto const ret = preflight1(ctx, T::getFlagsMask(ctx)))
        return ret;

    if (auto const ret = preflightUniversal(ctx))
        return ret;

    if (auto const ret = T::preflight(ctx))
        return ret;

    if (auto const ret = preflight2(ctx))
        return ret;

    return T::preflightSigValidated(ctx);
}

template <class T>
bool
Transactor::validNumericRange(std::optional<T> value, T max, T min)
{
    if (!value)
        return true;
    return value >= min && value <= max;
}

template <class T, class Unit>
bool
Transactor::validNumericRange(
    std::optional<T> value,
    unit::ValueUnit<Unit, T> max,
    unit::ValueUnit<Unit, T> min)
{
    return validNumericRange(value, max.value(), min.value());
}

template <class T>
bool
Transactor::validNumericMinimum(std::optional<T> value, T min)
{
    if (!value)
        return true;
    return value >= min;
}

template <class T, class Unit>
bool
Transactor::validNumericMinimum(std::optional<T> value, unit::ValueUnit<Unit, T> min)
{
    return validNumericMinimum(value, min.value());
}

}  // namespace xrpl
