#include <xrpl/tx/transactors/account/PQKeySet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/PQPublicKeyEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyForm.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>

namespace xrpl {

namespace {

// A publishing PQKeySet pays one base fee for each 10 bytes of the key form.
constexpr std::int64_t kPQKeySetBytesPerBaseFee = 10;

// The key id that a PQKeyID field names.
AccountID
keyIDOf(STTx const& tx)
{
    return AccountID::fromVoid(tx[sfPQKeyID].data());
}

}  // namespace

XRPAmount
PQKeySet::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    auto const baseFee = Transactor::calculateBaseFee(view, tx);

    // A published key is relayed by every server and stored by every node,
    // so publication pays for the bytes of the key form.
    if (auto const key = tx[~sfPQPublicKey])
    {
        return baseFee +
            XRPAmount{
                view.fees().base.drops() * unsafeCast<std::int64_t>(key->size()) /
                kPQKeySetBytesPerBaseFee};
    }
    return baseFee;
}

NotTEC
PQKeySet::preflight(PreflightContext const& ctx)
{
    auto const key = ctx.tx[~sfPQPublicKey];
    if (key.has_value() == ctx.tx.isFieldPresent(sfPQKeyID))
    {
        JLOG(ctx.j.debug()) << "PQKeySet: exactly one of PQPublicKey and PQKeyID is required.";
        return temMALFORMED;
    }

    auto const signature = ctx.tx[~sfPQKeySignature];
    if (!key)
    {
        if (signature)
        {
            JLOG(ctx.j.debug()) << "PQKeySet: PQKeySignature without PQPublicKey.";
            return temMALFORMED;
        }
        return tesSUCCESS;
    }

    auto const* const algorithm = keyAlgorithmOfKeyForm(*key);
    if (algorithm == nullptr)
    {
        JLOG(ctx.j.debug()) << "PQKeySet: PQPublicKey is not a key form.";
        return temMALFORMED;
    }

    if (signature)
    {
        if (signature->size() < algorithm->minSignatureSize ||
            signature->size() > algorithm->maxSignatureSize)
        {
            JLOG(ctx.j.debug()) << "PQKeySet: PQKeySignature has the wrong length.";
            return temMALFORMED;
        }
        return tesSUCCESS;
    }

    // Without PQKeySignature, the key proves that its holder publishes it by
    // signing the transaction itself.
    auto const keyID = ctx.tx.publishedPqKeyID();
    if (!keyID || ctx.tx.getSigningPubKey() != makeAccountReference(*keyID))
    {
        JLOG(ctx.j.debug()) << "PQKeySet: the key signs neither the transaction nor "
                               "PQKeySignature.";
        return temMALFORMED;
    }

    return tesSUCCESS;
}

NotTEC
PQKeySet::preflightSigValidated(PreflightContext const& ctx)
{
    // STTx::checkSign verifies PQKeySignature at ingress and in preflight2.
    // preflight2 checks no signature of a Batch inner transaction, so the
    // PQKeySignature of an inner PQKeySet is verified here, and only for it.
    // A simulation carries no signatures.
    auto const signature = ctx.tx[~sfPQKeySignature];
    if (!signature || !ctx.tx.isFlag(tfInnerBatchTxn) || (ctx.flags & TapDryRun) != 0u)
        return tesSUCCESS;

    auto const data = buildMultiSigningData(
        ctx.tx, ctx.tx[sfAccount], signingPrefix(SignatureRole::Transaction, true, ctx.rules));
    if (!verify(PublicKey(rawKey(ctx.tx[sfPQPublicKey])), data.slice(), *signature))
    {
        JLOG(ctx.j.debug()) << "PQKeySet: PQKeySignature does not verify.";
        return tefBAD_SIGNATURE;
    }

    return tesSUCCESS;
}

TER
PQKeySet::preclaim(PreclaimContext const& ctx)
{
    if (auto const keyID = ctx.tx.publishedPqKeyID())
    {
        if (ctx.view.exists(keylet::pqPublicKey(*keyID)))
        {
            JLOG(ctx.j.debug()) << "PQKeySet: the key is already published.";
            return tecDUPLICATE;
        }
        return tesSUCCESS;
    }

    PQPublicKeyEntryR const sle(keyIDOf(ctx.tx), ctx.view);
    if (!sle)
    {
        JLOG(ctx.j.debug()) << "PQKeySet: no PQPublicKey entry for PQKeyID.";
        return tecNO_ENTRY;
    }

    if (sle->at(sfOwner) != ctx.tx[sfAccount])
    {
        JLOG(ctx.j.debug()) << "PQKeySet: the PQPublicKey entry has another Owner.";
        return tecNO_PERMISSION;
    }

    return tesSUCCESS;
}

TER
PQKeySet::doApply()
{
    if (ctx_.tx.isFieldPresent(sfPQKeyID))
    {
        PQPublicKeyEntryW sle(keyIDOf(ctx_.tx), view(), j_);
        if (!sle)
            return tefINTERNAL;  // LCOV_EXCL_LINE
        return deleteEntry(view(), sle.mutableRawSle(), j_);
    }

    auto const sleAccount = view().peek(keylet::account(accountID_));
    if (!sleAccount)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    if (auto const ter = checkReserve(
            ctx_.getApplyViewContext(), sleAccount, preFeeBalance_, {.ownerCountDelta = 1}, j_);
        !isTesSuccess(ter))
        return ter;

    auto const key = ctx_.tx[sfPQPublicKey];
    auto const* const algorithm = keyAlgorithmOfKeyForm(key);
    auto const keyID = ctx_.tx.publishedPqKeyID();
    if (algorithm == nullptr || !keyID)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    PQPublicKeyEntryW sle(*keyID, view(), j_);
    sle.newSle();
    sle->at(sfPQPublicKeyType) = algorithm->keyFormType;
    sle->at(sfPQPublicKeyData) = rawKey(key);
    sle->at(sfOwner) = accountID_;
    sle.insertIntoView();

    auto const page =
        view().dirInsert(keylet::ownerDir(accountID_), sle.keylet(), describeOwnerDir(accountID_));
    if (!page)
        return tecDIR_FULL;
    sle->at(sfOwnerNode) = *page;

    increaseOwnerCount(ctx_.getApplyViewContext(), sleAccount, 1, j_);
    addSponsorToLedgerEntry(ctx_.getApplyViewContext(), sle.mutableRawSle());
    return tesSUCCESS;
}

TER
PQKeySet::deleteEntry(ApplyView& view, SLE::Ref sle, beast::Journal j)
{
    AccountID const owner = sle->at(sfOwner);
    if (!view.dirRemove(keylet::ownerDir(owner), sle->at(sfOwnerNode), sle->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "Unable to remove a PQPublicKey entry from its owner directory.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    auto const sleOwner = view.peek(keylet::account(owner));
    if (!sleOwner)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    decreaseOwnerCountForObject(view, sleOwner, sle, 1, j);
    view.erase(sle);
    return tesSUCCESS;
}

void
PQKeySet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // ValidPQPublicKey holds the checks of every PQPublicKey entry.
}

bool
PQKeySet::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
