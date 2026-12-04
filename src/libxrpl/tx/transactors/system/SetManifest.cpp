//------------------------------------------------------------------------------
/*
    This file is part of rippled: https://github.com/ripple/rippled
    Copyright (c) 2024 XRPL-Labs

    Permission to use, copy, modify, and/or distribute this software for any
    purpose  with  or without fee is hereby granted, provided that the above
    copyright notice and this permission notice appear in all copies.

    THE  SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
    WITH  REGARD  TO  THIS  SOFTWARE  INCLUDING  ALL  IMPLIED  WARRANTIES  OF
    MERCHANTABILITY  AND  FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
    ANY  SPECIAL ,  DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
    WHATSOEVER  RESULTING  FROM  LOSS  OF USE, DATA OR PROFITS, WHETHER IN AN
    ACTION  OF  CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
    OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
//==============================================================================

#include <xrpl/tx/transactors/system/SetManifest.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <optional>
#include <string>

namespace xrpl {

bool
hasManifestAuthorityMarkers(STTx const& tx) noexcept
{
    // Each field is read only when it is present, and as a Slice, so no read
    // throws and none allocates.
    return tx.getTxnType() == ttMANIFEST_SET && tx.isFieldPresent(sfSigningPubKey) &&
        tx[sfSigningPubKey].empty() && tx.isFieldPresent(sfTxnSignature) &&
        tx[sfTxnSignature].empty();
}

namespace {

// Build the only permitted outer transaction for `manifest`.
STTx
canonicalSetManifest(
    STObject const& manifest,
    AccountID const& account,
    std::optional<std::uint32_t> networkID,
    XRPAmount fee)
{
    return STTx(ttMANIFEST_SET, [&](STObject& obj) {
        obj.setAccountID(sfAccount, account);
        obj.setFieldU32(sfSequence, 0);
        if (networkID)
            obj.setFieldU32(sfNetworkID, *networkID);
        obj.setFieldAmount(sfFee, fee);
        obj.setFieldVL(sfSigningPubKey, Blob{});
        obj.setFieldVL(sfTxnSignature, Blob{});

        obj.peekFieldObject(sfManifest) = manifest;
    });
}

// The NetworkID a canonical envelope carries for this server's network.
//
// Networks above 1024 require the field and legacy networks forbid it
// (preflight0), so the canonical envelope follows the same rule.
std::optional<std::uint32_t>
canonicalNetworkID(std::uint32_t networkID)
{
    if (networkID > 1024)
        return networkID;
    return std::nullopt;
}

STObject const&
manifestObject(STTx const& tx)
{
    return tx.peekAtField(sfManifest).downcast<STObject>();
}

// What the ledger logic reads from a manifest.
struct ManifestKeys
{
    std::uint32_t sequence;
    PublicKey masterKey;
    // Absent for a revocation.
    std::optional<PublicKey> signingKey;
};

/**
 * The master key a manifest's sfPublicKey names.
 *
 * A uov key form is named by its 33 byte validator reference, as
 * deserializeManifest names it, so the account of a uov master key is
 * calcAccountID of that reference.
 */
std::optional<PublicKey>
manifestMasterKey(Slice const& field)
{
    if (pq::isInlineKey(field))
        return PublicKey(makeSlice(pq::makeValidatorReference(field)));
    if (!publicKeyType(field))
        return std::nullopt;
    return PublicKey(field);
}

/**
 * Whether the master key or the signing key of `manifest` is a uov key form.
 */
bool
holdsUovKeyForm(STObject const& manifest)
{
    auto const isForm = [&manifest](SF_VL const& field) {
        auto const key = manifest[~field];
        return key && pq::isInlineKey(*key);
    };
    return isForm(sfPublicKey) || isForm(sfSigningPubKey);
}

// The keys and the sequence of the sfManifest object of a transaction. A uov
// key is given as its 33 byte validator reference. preflight must have parsed
// `manifest`: a key of an unknown type throws here.
ManifestKeys
manifestKeys(STObject const& manifest)
{
    ManifestKeys keys{
        .sequence = manifest.getFieldU32(sfSequence),
        .masterKey = manifestMasterKey(manifest[sfPublicKey]).value(),
        .signingKey = std::nullopt};
    if (auto const signingKey = manifest[~sfSigningPubKey])
        keys.signingKey = manifestMasterKey(*signingKey).value();
    return keys;
}

}  // namespace

bool
isSetManifestBeforeActivation(STTx const& tx, Rules const& rules, std::uint32_t networkID) noexcept
{
    bool const onChainManifestsEnabled = rules.enabled(featureOnChainManifests);
    bool const quantumUovEnabled = pq::isEnabled(rules);
    if (onChainManifestsEnabled && quantumUovEnabled)
        return false;

    if (!hasManifestAuthorityMarkers(tx) || !hasCanonicalSetManifestShape(tx, networkID))
        return false;

    if (!onChainManifestsEnabled)
        return true;

    // A uov key form is a key of unknown type until QuantumUOV is enabled.
    try
    {
        return holdsUovKeyForm(manifestObject(tx));
    }
    catch (std::exception const&)
    {
        return false;
    }
}

bool
hasCanonicalSetManifestShape(STTx const& tx, std::uint32_t networkID) noexcept
{
    try
    {
        auto const& manifest = manifestObject(tx);
        auto const masterKey = manifestMasterKey(manifest[sfPublicKey]);
        if (!masterKey)
            return false;

        auto const canonical = canonicalSetManifest(
            manifest, calcAccountID(*masterKey), canonicalNetworkID(networkID), tx[sfFee].xrp());

        auto const actualBytes = tx.getSerializer();
        auto const canonicalBytes = canonical.getSerializer();
        return actualBytes.slice() == canonicalBytes.slice();
    }
    catch (std::exception const&)  // LCOV_EXCL_LINE each throw here is a std::exception
    {
        return false;
    }
}

std::optional<XRPAmount>
canonicalSetManifestFee(XRPAmount base, STObject const& manifest)
{
    // Every relayer must compute the same Fee, so it depends only on the voted
    // reference fee (ledger state, never local load) and the manifest's size.
    // Only the multipliers are fixed; a fee vote changes the canonical txid
    // once.
    constexpr std::int64_t kBaseUnits = 100;
    constexpr std::int64_t kUnitsPerByte = 10;
    constexpr auto kMaxDrops = std::numeric_limits<std::int64_t>::max();

    // Largest size for which kBaseUnits + bytes * kUnitsPerByte cannot overflow.
    constexpr std::uint64_t kMaxBytes = (kMaxDrops - kBaseUnits) / kUnitsPerByte;

    auto const bytes = manifest.getSerializer().getDataLength();

    // A non-positive base would make the transaction free.
    if (base <= beast::kZero || bytes == 0 || bytes > kMaxBytes)
        return std::nullopt;

    auto const units = kBaseUnits + (static_cast<std::int64_t>(bytes) * kUnitsPerByte);

    // base is positive, so this is an exact test for units * base overflowing.
    if (units > kMaxDrops / base.drops())
        return std::nullopt;

    XRPAmount const fee{base.drops() * units};
    if (!isLegalAmount(fee) || fee <= beast::kZero)
        return std::nullopt;
    return fee;
}

NotTEC
SetManifest::preflight(PreflightContext const& ctx)
{
    auto const& tx = ctx.tx;
    auto const& j = ctx.j;

    // The envelope carries no account signature: authority comes solely from
    // the manifest's own master and ephemeral signatures, which do not cover
    // it. So the whole envelope is one exact transaction per manifest, with
    // Account derived from the manifest's master key and NetworkID from this
    // server, and only the Fee mirrored here (checkFee() pins it). Checked
    // before any signature work, so a relayer cannot vary a field to mint
    // fresh txids that each cost manifest signature checks.
    if (!hasCanonicalSetManifestShape(tx, ctx.registry.get().getNetworkIDService().getNetworkID()))
    {
        JLOG(j.debug()) << "SetManifest: non-canonical envelope.";
        return temMALFORMED;
    }

    auto const& manifestObj = manifestObject(tx);

    // A uov key form is a key of unknown type without QuantumUOV.
    if (!pq::isEnabled(ctx.rules) && holdsUovKeyForm(manifestObj))
    {
        JLOG(j.debug()) << "SetManifest: uov key before QuantumUOV.";
        return temDISABLED;
    }

    // sfManifest must match the manifest template, within the bound of a
    // manifest from a peer under these rules. checkValidity() verifies its
    // signatures, and the shape check derived sfAccount from its master key.
    // Whether the master key is already revoked depends on ledger state, so
    // preclaim checks it.
    auto const manifest = deserializeManifest(manifestObj, j, maxManifestBytes(ctx.rules));
    if (!manifest)
    {
        JLOG(j.debug()) << "SetManifest: invalid manifest (deserializeManifest failed).";
        return temMALFORMED;
    }

    // The key types a manifest from a peer may have under these rules: a uov
    // master key needs a uov signing key.
    if (!validatorKeysEnabled(*manifest, ctx.rules))
    {
        JLOG(j.debug()) << "SetManifest: manifest keys not accepted under these rules.";
        return temMALFORMED;
    }

    return tesSUCCESS;
}

NotTEC
SetManifest::checkSeqProxy(ReadView const& view, STTx const& tx, beast::Journal)
{
    // The envelope is derived from the manifest alone, so it cannot depend on
    // account state: preflight pins sfSequence to 0, and the account sequence
    // is neither checked here nor consumed when the transaction applies.
    if (!view.exists(keylet::account(tx[sfAccount])))
        return terNO_ACCOUNT;
    return tesSUCCESS;
}

NotTEC
SetManifest::checkSign(PreclaimContext const&)
{
    // The manifest's own signatures are the authority; checkValidity()
    // verifies them.
    return tesSUCCESS;
}

TER
SetManifest::preclaim(PreclaimContext const& ctx)
{
    auto const id = ctx.tx[sfAccount];

    // The account must exist: it pays the fee and anchors sfManifestID.
    auto const sle = ctx.view.read(keylet::account(id));
    // LCOV_EXCL_START checkSeqProxy returned terNO_ACCOUNT for a missing account
    if (!sle)
        return terNO_ACCOUNT;
    // LCOV_EXCL_STOP

    auto const newManifest = manifestKeys(manifestObject(ctx.tx));

    // Replay protection. A byte-identical resubmission is rejected as
    // tefALREADY by checkPriorTxAndLastLedger, but the canonical Fee follows
    // the voted base fee, so the same manifest can arrive under a different
    // txid after a fee change. The strictly-increasing sequence test below
    // covers that, both within this ledger and in every later one. Either
    // result is tef, so a replay is never included and never claims a fee.
    //
    // The same goes for every other refusal here that turns on ledger state.
    // The envelope is unsigned and consumes no account sequence, so once
    // relayed anyone can resubmit it, in every ledger, for as long as the
    // state it was refused on stays as it is. A tec would charge the master
    // account its fee each time.
    if (auto const manifestID = sle->at(~sfManifestID))
    {
        // A dangling sfManifestID is a corrupt ledger; doApply reports it.
        if (auto const sleOld = ctx.view.read(Keylet{ltMANIFEST, *manifestID}))
        {
            auto const oldSequence = sleOld->at(sfSequence);
            if (oldSequence == std::numeric_limits<std::uint32_t>::max())
            {
                JLOG(ctx.j.debug())
                    << "SetManifest: New manifest submitted for revoked master. " << id;
                return tefREVOKED_MANIFEST;
            }

            if (newManifest.sequence <= oldSequence)
            {
                JLOG(ctx.j.debug()) << "SetManifest: Manifest sequence already passed. " << id;
                return tefPAST_MANIFEST_SEQ;
            }

            // At most one SetManifest of an account is applied in each
            // ledger, so that each one that takes a place in a ledger pays
            // its fee when the ledger closes. A revocation does not wait.
            //
            // A closed ledger threads the copy to its own sequence. An open
            // ledger threads nothing, so a copy that it wrote has no
            // sfPreviousTxnID; each copy from a closed ledger has one.
            bool const writtenInThisLedger = sleOld->at(sfPreviousTxnLgrSeq) == ctx.view.seq() ||
                sleOld->at(sfPreviousTxnID) == beast::kZero;
            if (writtenInThisLedger &&
                newManifest.sequence != std::numeric_limits<std::uint32_t>::max())
            {
                JLOG(ctx.j.debug())
                    << "SetManifest: A manifest of the account is in this ledger. " << id;
                return terRETRY;
            }
        }
    }

    // On-chain equivalent of the badMasterKey/badEphemeralKey sanity checks in
    // ManifestCache::applyManifest. keylet::manifest(masterKey) is 1:1 with the
    // account, but keylet::manifest(signingKey) is not: without this, a
    // manifest naming another validator's key as its ephemeral key would
    // collide with -- and clobber -- that validator's object.
    //
    // The two kinds of keylet share one namespace, so the master key's own
    // keylet can be held as well: by another account's ephemeral copy, when
    // this master key is that account's ephemeral key. Left to doApply, that
    // would be reported as a corrupt ledger.
    if (auto const sleMaster = ctx.view.read(keylet::manifest(newManifest.masterKey));
        sleMaster && sleMaster->at(sfAccount) != id)
    {
        JLOG(ctx.j.debug()) << "SetManifest: Master key already claimed as an ephemeral key "
                               "by another account. "
                            << id;
        return tefMANIFEST_KEY_IN_USE;
    }

    if (newManifest.signingKey)
    {
        auto const sleEphemeral = ctx.view.read(keylet::manifest(*newManifest.signingKey));
        if (sleEphemeral && sleEphemeral->at(sfAccount) != id)
        {
            JLOG(ctx.j.debug()) << "SetManifest: Ephemeral key already claimed by another "
                                   "account. "
                                << id;
            return tefMANIFEST_KEY_IN_USE;
        }

        // Held by this account, the object can only be the ephemeral copy of
        // its current manifest: the master copy is at another key, since a
        // manifest's two keys must differ. Every manifest cache refuses a
        // newer manifest that keeps the ephemeral key (badEphemeralKey), so
        // accepting one here would leave the ledger permanently ahead of what
        // any node believes. A rotation names a new key; a revocation none.
        if (sleEphemeral)
        {
            JLOG(ctx.j.debug()) << "SetManifest: Ephemeral key already used by this master "
                                   "key's current manifest. "
                                << id;
            return tefMANIFEST_KEY_IN_USE;
        }
    }

    // Each copy holds one owner reserve. Only the first manifest of an
    // account adds copies: a later one replaces two copies with two, or with
    // the one copy of a revocation.
    if (!sle->isFieldPresent(sfManifestID))
    {
        std::int32_t const copies = newManifest.signingKey ? 2 : 1;
        if (sle->at(sfBalance).xrp() <
            accountReserve(ctx.view, sle, ctx.j, {.ownerCountDelta = copies}))
        {
            JLOG(ctx.j.debug()) << "SetManifest: balance below the reserve. " << id;
            return terINSUF_RESERVE;
        }
    }

    return tesSUCCESS;
}

TER
SetManifest::doApply()
{
    auto const sle = view().peek(keylet::account(accountID_));
    // LCOV_EXCL_START preclaim read the same account in the same view
    if (!sle)
    {
        // A tec is replayable for this type, so the result is a tef.
        UNREACHABLE("xrpl::SetManifest::doApply : account exists");
        return tefINTERNAL;
    }
    // LCOV_EXCL_STOP

    STObject const& obj = manifestObject(ctx_.tx);
    auto const manifest = manifestKeys(obj);

    auto const ownerDir = keylet::ownerDir(accountID_);
    std::uint32_t erased = 0;
    // Takes a copy out of the owner directory and out of the ledger. Returns
    // false when the directory does not hold the copy.
    auto const erase = [&](std::shared_ptr<SLE> const& sleManifest) {
        if (!view().dirRemove(ownerDir, sleManifest->at(sfOwnerNode), sleManifest->key(), false))
        {
            JLOG(j_.error()) << "SetManifest: Old manifest object not in the owner directory !! "
                             << to_string(sleManifest->key());
            return false;
        }
        view().erase(sleManifest);
        ++erased;
        return true;
    };

    // A manifest is stored twice so it can be found from either key:
    //   keylet::manifest(masterKey)  -> obj1, sfManifestID -> obj2
    //   keylet::manifest(signingKey) -> obj2, sfManifestID -> obj1
    // A uov key is named by its 33 byte validator reference, so its keylet is
    // that of the reference; sfManifestData of each copy keeps the key forms.
    // A revoked manifest has no signing key, so it exists only as obj1 with no
    // sfManifestID. Both copies are erased and rewritten on every update so
    // they can never drift apart.
    if (std::optional<UInt256> const firstID = sle->at(~sfManifestID))
    {
        auto const sleMaster = view().peek(Keylet{ltMANIFEST, *firstID});
        if (!sleMaster || sleMaster->at(sfAccount) != accountID_)
        {
            JLOG(j_.error()) << "SetManifest: Old manifest object missing or "
                                "misowned (ID1) !! "
                             << strHex(*firstID);
            return tefBAD_LEDGER;
        }

        // Absent when the previous manifest was a revocation.
        if (std::optional<UInt256> const secondID = sleMaster->at(~sfManifestID))
        {
            auto const sleEphemeral = view().peek(Keylet{ltMANIFEST, *secondID});
            if (secondID == firstID || !sleEphemeral || sleEphemeral->at(sfAccount) != accountID_)
            {
                JLOG(j_.error()) << "SetManifest: Old manifest object missing, misowned or "
                                    "self-referential (ID2) !! "
                                 << strHex(*secondID);
                return tefBAD_LEDGER;
            }
            if (!erase(sleEphemeral))
                return tefBAD_LEDGER;
        }

        if (!erase(sleMaster))
            return tefBAD_LEDGER;
    }

    Keylet const klMan1 = keylet::manifest(manifest.masterKey);
    std::optional<Keylet> klMan2;
    if (manifest.signingKey)
        klMan2 = keylet::manifest(*manifest.signingKey);

    // Neither key may still be occupied: preclaim rejects a key held by another
    // account or by this account's current manifest, and the block above
    // cleared this account's own copies.
    if (view().exists(klMan1) || (klMan2 && view().exists(*klMan2)))
    {
        JLOG(j_.error()) << "SetManifest: Manifest keylet already occupied !! "
                         << strHex(klMan1.key);
        return tefBAD_LEDGER;
    }

    // Each copy holds the signed bytes of the manifest, so any node can
    // verify it (ManifestCache::applyLedger), and names the keys and the
    // sequence that the ledger logic reads. Returns false when the owner
    // directory has no room for the copy.
    auto const manifestData = obj.getSerializer();
    auto const write = [&](Keylet const& kl, std::optional<UInt256> const& other) {
        auto const sleManifest = std::make_shared<SLE>(kl);
        sleManifest->at(sfAccount) = accountID_;
        sleManifest->at(sfPublicKey) = manifest.masterKey.slice();
        if (manifest.signingKey)
            sleManifest->at(sfSigningPubKey) = manifest.signingKey->slice();
        sleManifest->at(sfSequence) = manifest.sequence;
        sleManifest->at(sfManifestData) = manifestData.slice();
        if (other)
            sleManifest->at(sfManifestID) = *other;
        auto const page = view().dirInsert(ownerDir, kl, describeOwnerDir(accountID_));
        if (!page)
            return false;
        sleManifest->at(sfOwnerNode) = *page;
        view().insert(sleManifest);
        return true;
    };

    if (!write(klMan1, klMan2 ? std::optional<UInt256>{klMan2->key} : std::nullopt) ||
        (klMan2 && !write(*klMan2, klMan1.key)))
    {
        // A tec is replayable for this type, so the result is a tef.
        return tefINTERNAL;
    }

    // Each copy holds one owner reserve of the account.
    std::uint32_t const written = klMan2 ? 2 : 1;
    if (written > erased)
    {
        increaseOwnerCount(view(), sle, {}, written - erased, j_);
    }
    else if (erased > written)
    {
        decreaseOwnerCount(view(), sle, {}, erased - written, j_);
    }

    sle->at(sfManifestID) = klMan1.key;
    view().update(sle);

    return tesSUCCESS;
}

TER
SetManifest::checkFee(PreclaimContext const& ctx, XRPAmount baseFee)
{
    // The envelope carries no account signature, so a relayer-chosen Fee would
    // be both a malleable field and a way to charge the master account. The
    // canonical Fee is priced from this view's voted base fee, which is the
    // parent ledger's: one exact value per fee setting. A mismatch is local,
    // not final: the same bytes are canonical on a server that has reached
    // the fee setting they were built for. The check also runs on a closed
    // ledger, so a proposer cannot charge the master account an arbitrary Fee
    // by skipping it. There the result is a tef: a tel is for the open ledger
    // of this server only.
    auto const canonical = canonicalSetManifestFee(ctx.view.fees().base, manifestObject(ctx.tx));
    if (!canonical || ctx.tx[sfFee].xrp() != *canonical)
    {
        JLOG(ctx.j.debug()) << "SetManifest: non-canonical fee: " << to_string(ctx.tx[sfFee].xrp());
        return ctx.view.open() ? TER{telMANIFEST_FEE_MISMATCH} : TER{tefFAILURE};
    }

    // A tec claims a fee and consumes nothing, so the same envelope would
    // claim again in a later ledger.
    if (auto const sleAccount = ctx.view.read(keylet::account(ctx.tx[sfAccount]));
        sleAccount && sleAccount->at(sfBalance).xrp() < *canonical)
    {
        JLOG(ctx.j.debug()) << "SetManifest: balance below the fee.";
        return terINSUF_FEE_B;
    }

    // The floor is the ordinary rule.
    return Transactor::checkFee(ctx, baseFee);
}

void
SetManifest::visitInvariantEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    if (isDelete)
    {
        if (before && before->getType() == ltMANIFEST)
        {
            erasedManifests_.emplace_back(before->key(), before->at(~sfManifestID));
            --manifestEntryChange_;
        }
        return;
    }

    if (after && after->getType() == ltACCOUNT_ROOT && after->at(sfAccount) == accountID_)
    {
        ownerCountChange_ += std::int64_t{after->at(sfOwnerCount)} -
            (before ? std::int64_t{before->at(sfOwnerCount)} : 0);
        return;
    }

    if (!after || after->getType() != ltMANIFEST)
        return;

    // An entry that was erased and inserted again at its key has a `before`.
    if (!before)
        ++manifestEntryChange_;

    if (after->at(sfAccount) != accountID_)
        foreignManifestEntry_ = true;
    writtenManifests_.push_back(after->key());
}

bool
SetManifest::finalizeInvariants(
    STTx const&,
    TER result,
    XRPAmount,
    ReadView const& view,
    beast::Journal const& j)
{
    // Every Manifest entry SetManifest writes belongs to the master key's
    // account, which is the transaction's Account.
    if (foreignManifestEntry_)
    {
        JLOG(j.fatal()) << "Invariant failed: SetManifest wrote a Manifest entry for another "
                           "account";
        return false;
    }

    // The checks below are of what doApply leaves. A result that is not a
    // success keeps no change of a Manifest entry, so it has nothing to
    // check.
    if (!isTesSuccess(result) && writtenManifests_.empty() && erasedManifests_.empty())
        return true;

    // A Manifest entry of this account, or null.
    auto const readOwn = [&](UInt256 const& key) -> std::shared_ptr<SLE const> {
        auto sle = view.read(keylet::unchecked(key));
        if (!sle || sle->getType() != ltMANIFEST || sle->at(sfAccount) != accountID_)
            return nullptr;
        return sle;
    };

    // The account names its master copy.
    auto const sleAccount = view.read(keylet::account(accountID_));
    auto const masterID = sleAccount ? sleAccount->at(~sfManifestID) : std::nullopt;
    auto const sleMaster = masterID ? readOwn(*masterID) : nullptr;
    if (!sleMaster)
    {
        JLOG(j.fatal()) << "Invariant failed: SetManifest left an account that names no Manifest "
                           "entry of its own";
        return false;
    }

    // The master copy and the signing copy name each other. Only a
    // revocation has no signing copy.
    auto const partnerID = sleMaster->at(~sfManifestID);
    if (partnerID)
    {
        auto const slePartner = readOwn(*partnerID);
        if (*partnerID == *masterID || !slePartner || slePartner->at(~sfManifestID) != masterID)
        {
            JLOG(j.fatal()) << "Invariant failed: SetManifest left a Manifest entry whose partner "
                               "is missing";
            return false;
        }
    }
    else if (sleMaster->at(sfSequence) != std::numeric_limits<std::uint32_t>::max())
    {
        JLOG(j.fatal()) << "Invariant failed: SetManifest left a Manifest entry with no partner "
                           "that is not a revocation";
        return false;
    }

    auto const isCurrent = [&](UInt256 const& key) { return key == *masterID || key == partnerID; };

    if (!std::ranges::all_of(writtenManifests_, isCurrent))
    {
        JLOG(j.fatal()) << "Invariant failed: SetManifest wrote a Manifest entry that the account "
                           "does not name";
        return false;
    }

    // An erased copy does not leave its partner in the ledger, unless the
    // partner is a copy of the manifest that is now current.
    auto const isErased = [&](UInt256 const& key) {
        return std::ranges::any_of(
            erasedManifests_, [&](auto const& erased) { return erased.first == key; });
    };
    for (auto const& [key, partner] : erasedManifests_)
    {
        if (partner && !isCurrent(*partner) && !isErased(*partner))
        {
            JLOG(j.fatal()) << "Invariant failed: SetManifest erased a Manifest entry and left "
                               "its partner";
            return false;
        }
    }

    // Each Manifest entry holds one owner reserve of the account.
    if (ownerCountChange_ != manifestEntryChange_)
    {
        JLOG(j.fatal()) << "Invariant failed: SetManifest left an owner count that does not match "
                           "the Manifest entries it created and deleted";
        return false;
    }

    return true;
}

std::optional<STTx>
makeSetManifestTx(Manifest const& manifest, std::uint32_t networkID, XRPAmount base)
{
    SerialIter manifestIter{makeSlice(manifest.serialized)};
    STObject const manifestObj{manifestIter, sfManifest};

    auto const fee = canonicalSetManifestFee(base, manifestObj);
    if (!fee)
        return std::nullopt;

    return canonicalSetManifest(
        manifestObj, calcAccountID(manifest.masterKey), canonicalNetworkID(networkID), *fee);
}

}  // namespace xrpl
