#include <xrpl/tx/transactors/account/KEMKeySet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <memory>

namespace xrpl {

NotTEC
KEMKeySet::preflight(PreflightContext const& ctx)
{
    if (auto const key = ctx.tx[~sfKEMPublicKey];
        key && !mlkemKeyValid(MLKEMVariant::MLKEM1024, *key))
        return temMALFORMED;
    return tesSUCCESS;
}

TER
KEMKeySet::preclaim(PreclaimContext const& ctx)
{
    if (!ctx.tx.isFieldPresent(sfKEMPublicKey) &&
        !ctx.view.exists(keylet::kemPublicKey(ctx.tx[sfAccount])))
        return tecNO_ENTRY;
    return tesSUCCESS;
}

TER
KEMKeySet::doApply()
{
    Keylet const entryKeylet = keylet::kemPublicKey(accountID_);
    auto const existing = view().peek(entryKeylet);

    auto const key = ctx_.tx[~sfKEMPublicKey];
    if (!key)
    {
        if (!existing)
            return tefINTERNAL;  // LCOV_EXCL_LINE
        return deleteEntry(view(), existing, accountID_, j_);
    }

    if (existing)
    {
        existing->at(sfKEMPublicKey) = *key;
        view().update(existing);
        return tesSUCCESS;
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

    auto const sle = std::make_shared<SLE>(entryKeylet);
    sle->at(sfAccount) = accountID_;
    sle->at(sfKEMPublicKey) = *key;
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
KEMKeySet::deleteEntry(ApplyView& view, SLE::Ref sle, AccountID const& owner, beast::Journal j)
{
    if (!view.dirRemove(keylet::ownerDir(owner), sle->at(sfOwnerNode), sle->key(), false))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "Unable to remove a KEMPublicKey entry from its owner directory.";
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
KEMKeySet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // ValidKEMPublicKey holds the checks of every KEMPublicKey entry.
}

bool
KEMKeySet::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
