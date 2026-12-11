#include <xrpl/tx/transactors/account/PublicKeySet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/PublishedKeyEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <stdexcept>
#include <utility>

namespace xrpl {

namespace {

// A publishing PublicKeySet pays one base fee for each 10 bytes of the key form.
constexpr std::int64_t kPublicKeySetBytesPerBaseFee = 10;

// The key id that a KeyID field names.
AccountID
keyIDOf(STTx const& tx)
{
    return AccountID::fromVoid(tx[sfKeyID].data());
}

}  // namespace

XRPAmount
PublicKeySet::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    auto const baseFee = Transactor::calculateBaseFee(view, tx);

    // A published key is relayed by every server and stored by every node,
    // so publication pays for the bytes of the key form.
    if (auto const key = tx[~sfKeyForm])
    {
        return baseFee +
            XRPAmount{
                view.fees().base.drops() * unsafeCast<std::int64_t>(key->size()) /
                kPublicKeySetBytesPerBaseFee};
    }
    return baseFee;
}

NotTEC
PublicKeySet::preflight(PreflightContext const& ctx)
{
    auto const key = ctx.tx[~sfKeyForm];
    if (key.has_value() == ctx.tx.isFieldPresent(sfKeyID))
    {
        JLOG(ctx.j.debug()) << "PublicKeySet: exactly one of KeyForm and KeyID is required.";
        return temMALFORMED;
    }

    auto const signature = ctx.tx[~sfKeySignature];
    if (!key)
    {
        if (signature)
        {
            JLOG(ctx.j.debug()) << "PublicKeySet: KeySignature without KeyForm.";
            return temMALFORMED;
        }
        return tesSUCCESS;
    }

    auto const type = uov::keyFormParameterSet(*key);
    if (!type)
    {
        JLOG(ctx.j.debug()) << "PublicKeySet: KeyForm is not a UOV key form.";
        return temMALFORMED;
    }

    if (signature)
    {
        if (signature->size() != uov::signatureBytes(*type))
        {
            JLOG(ctx.j.debug()) << "PublicKeySet: KeySignature has the wrong length.";
            return temMALFORMED;
        }
        return tesSUCCESS;
    }

    // Without KeySignature, the key proves that its holder publishes it by
    // signing the transaction itself.
    auto const keyID = ctx.tx.publishedKeyID();
    if (!keyID || ctx.tx.getSigningPubKey() != uov::makeAccountReference(*keyID))
    {
        JLOG(ctx.j.debug()) << "PublicKeySet: the key signs neither the transaction nor "
                               "KeySignature.";
        return temMALFORMED;
    }

    return tesSUCCESS;
}

NotTEC
PublicKeySet::preflightSigValidated(PreflightContext const& ctx)
{
    // preflight2 verifies KeySignature with the other signatures of a
    // transaction. It checks no signature of a Batch inner transaction, so the
    // possession signature of an inner PublicKeySet is verified here.
    auto const signature = ctx.tx[~sfKeySignature];
    if (!signature || !ctx.tx.isFlag(tfInnerBatchTxn) || (ctx.flags & TapDryRun) != 0u)
        return tesSUCCESS;

    auto const data = buildMultiSigningData(
        ctx.tx, ctx.tx[sfAccount], signingPrefix(SignatureRole::Transaction, true, ctx.rules));
    auto const verdict = uov::verify(ctx.tx[sfKeyForm], data.slice(), *signature);
    // LCOV_EXCL_START reached only when an allocation fails
    if (verdict == uov::Verdict::Unchecked)
    {
        Throw<std::runtime_error>("Cannot check a UOV signature: the key could not be expanded");
    }
    // LCOV_EXCL_STOP
    if (verdict != uov::Verdict::Valid)
    {
        JLOG(ctx.j.debug()) << "PublicKeySet: KeySignature does not verify.";
        return temINVALID;
    }

    return tesSUCCESS;
}

TER
PublicKeySet::preclaim(PreclaimContext const& ctx)
{
    if (auto const keyID = ctx.tx.publishedKeyID())
    {
        if (ctx.view.exists(keylet::publishedKey(*keyID)))
        {
            JLOG(ctx.j.debug()) << "PublicKeySet: the key is already published.";
            return tecDUPLICATE;
        }
        return tesSUCCESS;
    }

    PublishedKeyEntryR const sle(keyIDOf(ctx.tx), ctx.view);
    if (!sle)
    {
        JLOG(ctx.j.debug()) << "PublicKeySet: no PublishedKey entry for KeyID.";
        return tecNO_ENTRY;
    }

    if (sle->at(sfOwner) != ctx.tx[sfAccount])
    {
        JLOG(ctx.j.debug()) << "PublicKeySet: the PublishedKey entry has another Owner.";
        return tecNO_PERMISSION;
    }

    return tesSUCCESS;
}

TER
PublicKeySet::doApply()
{
    if (ctx_.tx.isFieldPresent(sfKeyID))
    {
        PublishedKeyEntryW sle(keyIDOf(ctx_.tx), view(), j_);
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

    auto const key = ctx_.tx[sfKeyForm];
    auto const type = uov::keyFormParameterSet(key);
    auto const keyID = ctx_.tx.publishedKeyID();
    if (!type || !keyID)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    PublishedKeyEntryW sle(*keyID, view(), j_);
    sle.newSle();
    sle->at(sfPublicKeyType) = std::to_underlying(*type);
    sle->at(sfPublicKeyData) = uov::rawKey(key);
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
PublicKeySet::deleteEntry(ApplyView& view, SLE::Ref sle, beast::Journal j)
{
    AccountID const owner = sle->at(sfOwner);
    if (!view.dirRemove(keylet::ownerDir(owner), sle->at(sfOwnerNode), sle->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "Unable to remove a PublishedKey entry from its owner directory.";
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
PublicKeySet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // ValidPublishedKey holds the checks of every PublishedKey entry.
}

bool
PublicKeySet::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
