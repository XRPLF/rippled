#include <xrpl/tx/apply.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/tx/PQKeyLedger.h>
#include <xrpl/tx/applySteps.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <expected>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

// This file owns HashRouterFlags::PRIVATE1-4 and PRIVATE7-8 in HashRouter.h.
// These are the first four; the other two are below.
constexpr HashRouterFlags kSfSigbad = HashRouterFlags::PRIVATE1;     // Signature is bad
constexpr HashRouterFlags kSfSiggood = HashRouterFlags::PRIVATE2;    // Signature is good
constexpr HashRouterFlags kSfLocalbad = HashRouterFlags::PRIVATE3;   // Local checks failed
constexpr HashRouterFlags kSfLocalgood = HashRouterFlags::PRIVATE4;  // Local checks passed

// Before fixCleanup3_4_0, a signature in an alternate role field, such as
// sfSponsorSignature, covered the same bytes as the top level signature. Which
// bytes a role signature must cover therefore depends on whether the fix is
// enabled, but the four flags above record only the verdict, not the rules that
// produced it. A verdict reached under one prefix would otherwise be reused
// under the other.
//
// The two flags below hold the verdict for the pre-fix prefixes, so the pre-fix
// and post-fix verdicts occupy separate slots and neither is ever read in the
// other's era. Nothing is cleared when the amendment activates: setFlags only
// sets bits, so a stale pre-fix verdict simply stops being read and ages out
// with the rest of the routing table.
//
// This is not one switchover at a single instant. The era is chosen per call
// from the rules passed in, and callers do not agree on the rules: relay and
// submit verify against the validated rules, which lag the open ledger rules
// that preflight2 verifies against. At the amendment's flag ledger the same
// transaction can therefore be checked under both prefixes, on the same node,
// at the same time.
//
// Remove these two flags, and oldPrefixSig below, when Cleanup3_4_0 is retired
// in features.macro.
constexpr HashRouterFlags kSfSigbadOldPrefix = HashRouterFlags::PRIVATE7;
constexpr HashRouterFlags kSfSiggoodOldPrefix = HashRouterFlags::PRIVATE8;

//------------------------------------------------------------------------------

namespace {

/**
 * Whether `tx` claims the manifest's own signatures as its authority.
 *
 * Such a SetManifest has empty SigningPubKey and TxnSignature, so the account
 * signature check does not apply to it.
 */
bool
isManifestAuthorized(STTx const& tx, Rules const& rules)
{
    return rules.enabled(featureOnChainManifests) && hasManifestAuthorityMarkers(tx) &&
        tx.isFieldPresent(sfManifest);
}

/**
 * The signature check of a manifest-authorized SetManifest.
 *
 * Structural nonsense must not buy manifest signature checks, so the envelope
 * shape is checked first. The Fee depends on ledger fee state, which
 * checkValidity does not have; ingress callers pin it first with
 * checkManifestIngressFee(), and the transactor pins it against the applying
 * view in checkFee().
 */
std::expected<void, std::string>
checkManifestAuthority(STTx const& tx, std::uint32_t networkID)
{
    if (!hasCanonicalSetManifestShape(tx, networkID))
        return std::unexpected("Manifest-authorized envelope is not canonical");

    auto const manifest = deserializeManifest(tx.peekAtField(sfManifest).downcast<STObject>());
    if (!manifest || !manifest->verify())
        return std::unexpected("Manifest signature is bad");

    return {};
}

}  // namespace

std::pair<Validity, std::string>
checkValidity(
    HashRouter& router,
    STTx const& tx,
    Rules const& rules,
    std::uint32_t networkID,
    std::shared_ptr<ReadView const> const& pqKeyLedger)
{
    auto const id = tx.getTransactionID();
    auto const flags = router.getFlags(id);

    // Batch inner transactions are never independently valid: they are applied
    // within their batch, not through checkValidity. Reaching here means one was
    // relayed or submitted on its own, so mark it bad regardless of the
    // amendment (like PeerImp and NetworkOPs).
    if (tx.isFlag(tfInnerBatchTxn))
    {
        router.setFlags(id, kSfSigbad);
        return {Validity::SigBad, "Batch inner transactions are never considered validly signed."};
    }

    // A canonical SetManifest envelope cannot verify before OnChainManifests is
    // enabled: it has no account signature. Nor can one whose manifest holds a
    // uov key form before QuantumUOV is enabled. Its ID can verify once the
    // amendment is enabled, so the verdict is not cached, in the same way as
    // the era-scoped slots below. Any other SetManifest takes the ordinary path.
    if (isSetManifestBeforeActivation(tx, rules, networkID))
        return {Validity::SigBad, "An amendment this SetManifest needs is not enabled."};

    // A transaction refused only because featureQuantum is disabled gets no cached verdict, so it
    // is judged again once the amendment is enabled, and a good verdict reached with the amendment
    // is not read without it. enabledPublicKeyType refuses its Dilithium key, so no signature is
    // verified.
    if (quantumGatesSignature(tx, rules))
        return {Validity::SigBad, "Invalid signature."};

    // A transaction refused only because featureQuantumFalcon is disabled gets no cached verdict,
    // so it is judged again once the amendment is enabled, and a good verdict reached with the
    // amendment is not read without it. enabledPublicKeyType refuses its Falcon key, so no
    // signature is verified.
    if (falconGatesSignature(tx, rules))
        return {Validity::SigBad, "Invalid signature."};

    // The same for a SHRINCS key while featureQuantumShrincs is disabled.
    if (shrincsGatesSignature(tx, rules))
        return {Validity::SigBad, "Invalid signature."};

    // The same for a SLH-DSA key while featureQuantumSphincs is disabled.
    if (sphincsGatesSignature(tx, rules))
        return {Validity::SigBad, "Invalid signature."};

    // The same for an ML-DSA-65 key while featureQuantumMLDSA65 is disabled.
    if (mldsa65GatesSignature(tx, rules))
        return {Validity::SigBad, "Invalid signature."};

    // Once featureQuantumSunset is enabled, a secp256k1 or an ed25519 key signs nothing. The check
    // is before the cache, so a good verdict reached before the amendment is not read, and the
    // reason names the amendment: the submit handler returns it to the sender.
    if (sunsetGatesSignature(tx, rules))
        return {Validity::SigBad, "Key type retired by QuantumSunset."};

    // Pick the cache slot for this call's era; see kSfSiggoodOldPrefix above.
    // Only a transaction that carries a role signature, and only while the fix
    // is disabled, uses the separate slot. Every other transaction, and every
    // transaction once the fix is enabled, uses the ordinary flags and verifies
    // exactly once, so there is no steady state cost.
    //
    // Both directions matter. A good verdict from before the fix must not let a
    // signature moved between roles survive the amendment, and a bad verdict
    // from before the fix must not condemn a transaction that the new prefixes
    // accept.
    //
    // Whether a transaction carries a role signature is fixed for its ID: the
    // fields are kNotSigning, so they are excluded from the signed bytes, but
    // they are still covered by the transaction ID. Repeat calls for one ID
    // therefore always agree on which slot pair to use.
    bool const oldPrefixSig = !rules.enabled(fixCleanup3_4_0) &&
        (tx.isFieldPresent(sfSponsorSignature) || tx.isFieldPresent(sfCounterpartySignature));
    auto const sigbadFlag = oldPrefixSig ? kSfSigbadOldPrefix : kSfSigbad;
    auto const siggoodFlag = oldPrefixSig ? kSfSiggoodOldPrefix : kSfSiggood;

    // Without QuantumUOV a UOV account reference is a key of unknown type, so a
    // verdict on a transaction that signs with one holds only for the QuantumUOV
    // value it was reached under. Without QuantumUOV no verdict on such a
    // transaction is read or kept: every kept verdict on it was reached with
    // QuantumUOV. Whether a transaction signs with a reference is fixed by its ID.
    auto const references = tx.pqKeyReferences();
    if (!references.empty() && !pq::isEnabled(rules))
        return {Validity::SigBad, "Transaction signs with a UOV reference before QuantumUOV."};

    if (any(flags & sigbadFlag))
    {
        // Signature is known bad
        return {Validity::SigBad, "Transaction has bad signature."};
    }

    // A UOV account reference is verified against the screening ledger. A
    // good verdict is kept only when every reference resolved; a reference
    // that does not resolve is left to Transactor::checkSign at apply, and
    // the verdict is not kept. A bad verdict is kept: it comes from a key
    // that resolved, and a key id binds its key.
    if (!any(flags & siggoodFlag))
    {
        STTx::PQKeyLookup lookup;
        bool resolved = true;
        if (!references.empty())
        {
            if (pqKeyLedger)
                lookup = pqkey::makeLookup(*pqKeyLedger);
            auto const ownKeyID = tx.publishedPQKeyID();
            resolved = std::ranges::all_of(references, [&](AccountID const& keyID) {
                return keyID == ownKeyID || (pqKeyLedger && pqkey::read(*pqKeyLedger, keyID));
            });
        }

        auto const sigVerify = isManifestAuthorized(tx, rules)
            ? checkManifestAuthority(tx, networkID)
            : tx.checkSign(rules, lookup, STTx::PQReferencePolicy::Defer);
        if (!sigVerify)
        {
            router.setFlags(id, sigbadFlag);
            return {Validity::SigBad, sigVerify.error()};
        }
        if (resolved)
            router.setFlags(id, siggoodFlag);
    }

    // Signature is now known good
    if (any(flags & kSfLocalbad))
    {
        // ...but the local checks
        // are known bad.
        return {Validity::SigGoodOnly, "Local checks failed."};
    }

    if (any(flags & kSfLocalgood))
    {
        // ...and the local checks
        // are known good.
        return {Validity::Valid, ""};
    }

    // Do the local checks
    std::string reason;
    if (!passesLocalChecks(tx, reason))
    {
        router.setFlags(id, kSfLocalbad);
        return {Validity::SigGoodOnly, reason};
    }
    router.setFlags(id, kSfLocalgood);
    return {Validity::Valid, ""};
}

bool
sigBadIsFinal(STTx const& tx, Rules const& rules)
{
    if (!rules.enabled(fixCleanup3_4_0) &&
        (tx.isFieldPresent(sfSponsorSignature) || tx.isFieldPresent(sfCounterpartySignature)))
        return false;
    if (falconGatesSignature(tx, rules))
        return false;
    if (shrincsGatesSignature(tx, rules))
        return false;
    if (sphincsGatesSignature(tx, rules))
        return false;
    if (mldsa65GatesSignature(tx, rules))
        return false;
    if (sunsetGatesSignature(tx, rules))
        return false;
    return (pq::isEnabled(rules) || tx.pqKeyReferences().empty()) &&
        !quantumGatesSignature(tx, rules);
}

bool
quantumGatesSignature(STTx const& tx, Rules const& rules)
{
    if (rules.enabled(featureQuantum))
        return false;

    auto const hasDilithiumKey = [](STObject const& sigObject) {
        return sigObject.isFieldPresent(sfSigningPubKey) &&
            publicKeyType(makeSlice(sigObject.getFieldVL(sfSigningPubKey))) == KeyType::Dilithium;
    };
    // A signature object signs with its own key or through its Signers.
    auto const signsWithDilithium = [&hasDilithiumKey](STObject const& sigObject) {
        if (hasDilithiumKey(sigObject))
            return true;
        return sigObject.isFieldPresent(sfSigners) &&
            std::ranges::any_of(sigObject.getFieldArray(sfSigners), hasDilithiumKey);
    };

    if (signsWithDilithium(tx))
        return true;
    for (auto const* field : {&sfCounterpartySignature, &sfSponsorSignature})
    {
        if (tx.isFieldPresent(*field) && signsWithDilithium(tx.getFieldObject(*field)))
            return true;
    }
    if (tx.isFieldPresent(sfBatchSigners))
    {
        for (auto const& batchSigner : tx.getFieldArray(sfBatchSigners))
        {
            if (signsWithDilithium(batchSigner))
                return true;
        }
    }
    return false;
}

bool
falconGatesSignature(STTx const& tx, Rules const& rules)
{
    if (rules.enabled(featureQuantumFalcon))
        return false;

    auto const hasFalconKey = [](STObject const& sigObject) {
        return sigObject.isFieldPresent(sfSigningPubKey) &&
            publicKeyType(makeSlice(sigObject.getFieldVL(sfSigningPubKey))) == KeyType::Falcon;
    };
    // A signature object signs with its own key or through its Signers.
    auto const signsWithFalcon = [&hasFalconKey](STObject const& sigObject) {
        if (hasFalconKey(sigObject))
            return true;
        return sigObject.isFieldPresent(sfSigners) &&
            std::ranges::any_of(sigObject.getFieldArray(sfSigners), hasFalconKey);
    };

    if (signsWithFalcon(tx))
        return true;
    for (auto const* field : {&sfCounterpartySignature, &sfSponsorSignature})
    {
        if (tx.isFieldPresent(*field) && signsWithFalcon(tx.getFieldObject(*field)))
            return true;
    }
    if (tx.isFieldPresent(sfBatchSigners))
    {
        for (auto const& batchSigner : tx.getFieldArray(sfBatchSigners))
        {
            if (signsWithFalcon(batchSigner))
                return true;
        }
    }
    return false;
}

bool
shrincsGatesSignature(STTx const& tx, Rules const& rules)
{
    return !rules.enabled(featureQuantumShrincs) && pq::signsWithShrincs(tx);
}

bool
sphincsGatesSignature(STTx const& tx, Rules const& rules)
{
    return !rules.enabled(featureQuantumSphincs) && pq::signsWithSphincs(tx);
}

bool
mldsa65GatesSignature(STTx const& tx, Rules const& rules)
{
    return !rules.enabled(featureQuantumMLDSA65) && pq::signsWithMLDSA65(tx);
}

bool
sunsetGatesSignature(STTx const& tx, Rules const& rules)
{
    return rules.enabled(featureQuantumSunset) && pq::signsWithClassical(tx);
}

void
forceValidity(HashRouter& router, UInt256 const& txid, Validity validity)
{
    // Callers reach here when they deliberately skip signature verification,
    // such as a cluster peer that trusts its neighbor's checks, or a
    // configuration that turns signature checks off. Nothing was verified, so
    // there is no prefix era to record. Mark both of checkValidity's signature
    // slots good: otherwise the forced verdict is ignored for a role-signature
    // transaction until fixCleanup3_4_0 is enabled, and the signature the
    // caller meant to skip gets verified after all. Marking both cannot leak a
    // verdict across eras, because no verdict was reached, and this is the only
    // place the distinction can be recorded: kSfSiggood alone does not say
    // whether checkValidity verified a post-fix signature or a caller forced
    // the result. An already cached bad verdict still wins, since checkValidity
    // tests its bad flag first. Drop kSfSiggoodOldPrefix when Cleanup3_4_0 is
    // retired.
    HashRouterFlags flags = HashRouterFlags::UNDEFINED;
    switch (validity)
    {
        case Validity::Valid:
            flags |= kSfLocalgood;
            [[fallthrough]];
        case Validity::SigGoodOnly:
            flags |= kSfSiggood | kSfSiggoodOldPrefix;
            [[fallthrough]];
        case Validity::SigBad:
            // would be silly to call directly
            break;
    }
    if (any(flags))
        router.setFlags(txid, flags);
}

template <typename PreflightChecks>
ApplyResult
apply(ServiceRegistry& registry, OpenView& view, PreflightChecks&& preflightChecks)
{
    return doApply(preclaim(preflightChecks(), registry, view), registry, view);
}

ApplyResult
apply(ServiceRegistry& registry, OpenView& view, STTx const& tx, ApplyFlags flags, beast::Journal j)
{
    return apply(
        registry, view, [&] mutable { return preflight(registry, view.rules(), tx, flags, j); });
}

ApplyResult
apply(
    ServiceRegistry& registry,
    OpenView& view,
    UInt256 const& parentBatchId,
    STTx const& tx,
    ApplyFlags flags,
    beast::Journal j)
{
    return apply(registry, view, [&] mutable {
        return preflight(registry, view.rules(), parentBatchId, tx, flags, j);
    });
}

static bool
applyBatchTransactions(
    ServiceRegistry& registry,
    OpenView& batchView,
    STTx const& batchTxn,
    beast::Journal j)
{
    XRPL_ASSERT(
        batchTxn.getTxnType() == ttBATCH && !batchTxn.getFieldArray(sfRawTransactions).empty(),
        "Batch transaction missing sfRawTransactions");

    auto const parentBatchId = batchTxn.getTransactionID();
    auto const mode = batchTxn.getFlags();

    auto const applyOneTransaction = [&registry, &j, &parentBatchId, &batchView](STTx const& tx) {
        OpenView perTxBatchView(kBatchView, batchView);

        auto const ret = apply(registry, perTxBatchView, parentBatchId, tx, TapBatch, j);
        XRPL_ASSERT(
            ret.applied == (isTesSuccess(ret.ter) || isTecClaim(ret.ter)),
            "Inner transaction should not be applied");

        JLOG(j.debug()) << "BatchTrace[" << parentBatchId << "]: " << tx.getTransactionID() << " "
                        << (ret.applied ? "applied" : "failure") << ": " << transToken(ret.ter);

        // If the transaction should be applied push its changes to the
        // whole-batch view.
        // NOTE: each inner tx is individually capped at kOversizeMetaDataCap;
        // there is no aggregate cap here. Bounded by kMaxBatchTxCount * cap,
        // which standalone txns can already produce in one ledger.
        if (ret.applied && (isTesSuccess(ret.ter) || isTecClaim(ret.ter)))
            perTxBatchView.apply(batchView);

        return ret;
    };

    int applied = 0;

    for (auto const& stx : batchTxn.getBatchTransactions())
    {
        auto const result = applyOneTransaction(*stx);
        XRPL_ASSERT(
            result.applied == (isTesSuccess(result.ter) || isTecClaim(result.ter)),
            "Outer Batch failure, inner transaction should not be applied");

        if (result.applied)
            ++applied;

        if (!isTesSuccess(result.ter))
        {
            if ((mode & tfAllOrNothing) != 0u)
                return false;

            if ((mode & tfUntilFailure) != 0u)
                break;
        }
        else if ((mode & tfOnlyOne) != 0u)
        {
            break;
        }
    }

    return applied != 0;
}

ApplyTransactionResult
applyTransaction(
    ServiceRegistry& registry,
    OpenView& view,
    STTx const& txn,
    bool retryAssured,
    ApplyFlags flags,
    beast::Journal j)
{
    // Returns false if the transaction has need not be retried.
    if (retryAssured)
        flags = flags | TapRetry;

    JLOG(j.debug()) << "TXN " << txn.getTransactionID() << (retryAssured ? "/retry" : "/final");

    try
    {
        auto const result = apply(registry, view, txn, flags, j);

        if (result.applied)
        {
            JLOG(j.debug()) << "Transaction applied: " << transToken(result.ter);

            // The batch transaction was just applied; now we need to apply
            // its inner transactions as necessary.
            if (isTesSuccess(result.ter) && txn.getTxnType() == ttBATCH)
            {
                OpenView wholeBatchView(kBatchView, view);

                if (applyBatchTransactions(registry, wholeBatchView, txn, j))
                    wholeBatchView.apply(view);
            }

            return ApplyTransactionResult::Success;
        }

        if (isTefFailure(result.ter) || isTemMalformed(result.ter) || isTelLocal(result.ter))
        {
            // failure
            JLOG(j.debug()) << "Transaction failure: " << transHuman(result.ter);
            return ApplyTransactionResult::Fail;
        }

        JLOG(j.debug()) << "Transaction retry: " << transHuman(result.ter);
        return ApplyTransactionResult::Retry;
    }
    catch (std::exception const& ex)
    {
        JLOG(j.warn()) << "Throws: " << ex.what();
        return ApplyTransactionResult::Fail;
    }
}

}  // namespace xrpl
