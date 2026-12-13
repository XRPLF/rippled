#include <xrpl/tx/transactors/account/PQKeySet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace xrpl {

namespace {

/**
 * The key id that a PQKeyID field names.
 */
AccountID
keyIDOf(STTx const& tx)
{
    return AccountID::fromVoid(tx[sfPQKeyID].data());
}

}  // namespace

bool
PQKeySet::checkExtraFeatures(PreflightContext const& ctx)
{
    // The .amendment entry of transactions.macro gates on QuantumUOV.
    return pq::isEnabled(ctx.rules);
}

XRPAmount
PQKeySet::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    auto const baseFee = Transactor::calculateBaseFee(view, tx);

    // A published key is relayed by every server and stored by every node,
    // so publication pays one drop for each byte of the key form.
    if (auto const key = tx[~sfPQPublicKey])
        return baseFee + XRPAmount{unsafeCast<std::int64_t>(key->size())};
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

    auto const type = pq::inlineKeyType(*key);
    if (!type)
    {
        JLOG(ctx.j.debug()) << "PQKeySet: PQPublicKey is not a UOV key form.";
        return temMALFORMED;
    }

    if (signature)
    {
        if (signature->size() != pq::signatureBytes(*type))
        {
            JLOG(ctx.j.debug()) << "PQKeySet: PQKeySignature has the wrong length.";
            return temMALFORMED;
        }
        return tesSUCCESS;
    }

    // Without PQKeySignature, the key proves that its holder publishes it by
    // signing the transaction itself.
    if (ctx.tx.getSigningPubKey() != pq::makeReference(pq::calcAccountID(*key)))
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
    auto const signature = ctx.tx[~sfPQKeySignature];
    if (!signature || (ctx.flags & TapDryRun) != 0u)
        return tesSUCCESS;

    auto const data = buildMultiSigningData(
        ctx.tx, ctx.tx[sfAccount], signingPrefix(SignatureRole::Transaction, true, ctx.rules));
    if (!pq::verify(ctx.tx[sfPQPublicKey], data.slice(), *signature))
    {
        JLOG(ctx.j.debug()) << "PQKeySet: PQKeySignature does not verify.";
        return tefBAD_SIGNATURE;
    }

    return tesSUCCESS;
}

TER
PQKeySet::preclaim(PreclaimContext const& ctx)
{
    if (auto const key = ctx.tx[~sfPQPublicKey])
    {
        if (ctx.view.exists(keylet::pqPublicKey(pq::calcAccountID(*key))))
        {
            JLOG(ctx.j.debug()) << "PQKeySet: the key is already published.";
            return tecDUPLICATE;
        }
        return tesSUCCESS;
    }

    auto const sle = ctx.view.read(keylet::pqPublicKey(keyIDOf(ctx.tx)));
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
        auto const sle = view().peek(keylet::pqPublicKey(keyIDOf(ctx_.tx)));
        if (!sle)
            return tefINTERNAL;  // LCOV_EXCL_LINE
        return deleteEntry(view(), sle, accountID_, j_);
    }

    auto const sleAccount = view().peek(keylet::account(accountID_));
    if (!sleAccount)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    if (auto const ter = checkReserve(
            ctx_.getApplyViewContext(),
            sleAccount,
            preFeeBalance_,
            nullptr,
            {.ownerCountDelta = 1},
            j_);
        !isTesSuccess(ter))
        return ter;

    auto const key = ctx_.tx[sfPQPublicKey];
    auto const type = pq::inlineKeyType(key);
    if (!type)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    Keylet const entryKeylet = keylet::pqPublicKey(pq::calcAccountID(key));
    auto const sle = std::make_shared<SLE>(entryKeylet);
    sle->at(sfPQPublicKeyType) = std::to_underlying(*type);
    sle->at(sfPQPublicKeyData) = pq::rawKey(key);
    sle->at(sfOwner) = accountID_;
    view().insert(sle);

    auto const page =
        view().dirInsert(keylet::ownerDir(accountID_), entryKeylet, describeOwnerDir(accountID_));
    if (!page)
        return tecDIR_FULL;  // LCOV_EXCL_LINE
    sle->at(sfOwnerNode) = *page;

    increaseOwnerCount(view(), sleAccount, nullptr, 1, j_);
    return tesSUCCESS;
}

TER
PQKeySet::deleteEntry(ApplyView& view, SLE::Ref sle, AccountID const& owner, beast::Journal j)
{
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
