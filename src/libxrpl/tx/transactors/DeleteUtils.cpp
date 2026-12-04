#include <xrpl/tx/transactors/DeleteUtils.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/NFTokenHelpers.h>
#include <xrpl/ledger/helpers/OfferHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/transactors/account/PQKeySet.h>
#include <xrpl/tx/transactors/account/SetPasskeyList.h>
#include <xrpl/tx/transactors/account/SignerListSet.h>
#include <xrpl/tx/transactors/contract/ContractDelete.h>
#include <xrpl/tx/transactors/delegate/DelegateSet.h>
#include <xrpl/tx/transactors/did/DIDDelete.h>
#include <xrpl/tx/transactors/firewall/WithdrawPreauth.h>
#include <xrpl/tx/transactors/oracle/OracleDelete.h>
#include <xrpl/tx/transactors/payment/DepositPreauth.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace xrpl {

// Local function definitions that provides signature compatibility.
TER
offerDelete(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return offerDelete(view, sleDel, j);
}

TER
removeSignersFromLedger(
    ServiceRegistry& registry,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return SignerListSet::removeFromLedger(registry, view, account, j);
}

TER
removeTicketFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const&,
    beast::Journal j)
{
    return Transactor::ticketDelete(view, account, delIndex, j);
}

TER
removeDepositPreauthFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const&,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const&,
    beast::Journal j)
{
    return DepositPreauth::removeFromLedger(view, delIndex, j);
}

TER
removeNFTokenOfferFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal)
{
    if (!nft::deleteTokenOffer(view, sleDel))
        return tefBAD_LEDGER;

    return tesSUCCESS;
}

TER
removeDIDFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return DIDDelete::deleteSLE(view, sleDel, account, j);
}

TER
removeOracleFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const&,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return OracleDelete::deleteOracle(view, sleDel, account, j);
}

TER
removeCredentialFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const&,
    uint256 const&,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return credentials::deleteSLE(view, sleDel, j);
}

TER
removeDelegateFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return DelegateSet::deleteDelegate(view, sleDel, j);
}

TER
removeWithdrawPreauthFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const&,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const&,
    beast::Journal j)
{
    return WithdrawPreauth::removeFromLedger(view, delIndex, j);
}

TER
removePasskeyListFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const&,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return SetPasskeyList::deleteSLE(view, sleDel, account, j);
}

// A bin share snapshot records only the fees accrued since a deposit; it was exempted from the
// owner count when it was created, so removing it leaves the count as it is.
TER
removeAMMBinHoldingFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const&,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    if (!view.dirRemove(keylet::ownerDir(account), (*sleDel)[sfOwnerNode], sleDel->key(), true))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "AccountDelete: unable to remove a bin share snapshot from its owner.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }
    view.erase(sleDel);
    return tesSUCCESS;
}

TER
removePQPublicKeyFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const&,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return PQKeySet::deleteEntry(view, sleDel, account, j);
}

TER
removeSponsorshipFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const&,
    uint256 const&,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return deleteSponsorshipObject(view, sleDel, j);
}

TER
removeContractFromLedger(
    ServiceRegistry&,
    ApplyView& view,
    AccountID const& account,
    uint256 const& delIndex,
    std::shared_ptr<SLE> const& sleDel,
    beast::Journal j)
{
    return ContractDelete::deleteContract(view, sleDel, account, j);
}

// Return nullptr if the LedgerEntryType represents an obligation that can't
// be deleted.  Otherwise return the pointer to the function that can delete
// the non-obligation
DeleterFuncPtr
nonObligationDeleter(LedgerEntryType t)
{
    switch (t)
    {
        case ltOFFER:
            return offerDelete;
        case ltSIGNER_LIST:
            return removeSignersFromLedger;
        case ltTICKET:
            return removeTicketFromLedger;
        case ltDEPOSIT_PREAUTH:
            return removeDepositPreauthFromLedger;
        case ltNFTOKEN_OFFER:
            return removeNFTokenOfferFromLedger;
        case ltDID:
            return removeDIDFromLedger;
        case ltORACLE:
            return removeOracleFromLedger;
        case ltCREDENTIAL:
            return removeCredentialFromLedger;
        case ltDELEGATE:
            return removeDelegateFromLedger;
        case ltPASSKEY_LIST:
            return removePasskeyListFromLedger;
        case ltWITHDRAW_PREAUTH:
            return removeWithdrawPreauthFromLedger;
        case ltAMM_BIN_HOLDING:
            return removeAMMBinHoldingFromLedger;
        case ltPQ_PUBLIC_KEY:
            return removePQPublicKeyFromLedger;
        case ltSPONSORSHIP:
            return removeSponsorshipFromLedger;
        case ltCONTRACT:
            return removeContractFromLedger;
        default:
            return nullptr;
    }
}

TER
deletePreclaim(
    PreclaimContext const& ctx,
    std::uint32_t seqDelta,
    AccountID const account,
    AccountID const dest,
    bool isPseudoAccount)
{
    auto const destSle = ctx.view.read(keylet::account(dest));

    if (!destSle)
        return tecNO_DST;

    if ((((*destSle)[sfFlags] & lsfRequireDestTag) != 0u) && !ctx.tx[~sfDestinationTag])
        return tecDST_TAG_NEEDED;

    // If credentials are provided - check them anyway
    if (auto const err = credentials::valid(ctx.tx, ctx.view, account, ctx.j); !isTesSuccess(err))
        return err;

    // if credentials then postpone auth check to doApply, to check for expired
    // credentials
    if (!ctx.tx.isFieldPresent(sfCredentialIDs))
    {
        // Check whether the destination account requires deposit authorization.
        if ((destSle->getFlags() & lsfDepositAuth) != 0u)
        {
            if (!ctx.view.exists(keylet::depositPreauth(dest, account)) && !isPseudoAccount)
                return tecNO_PERMISSION;
        }
    }

    auto const srcSle = ctx.view.read(keylet::account(account));
    XRPL_ASSERT(srcSle, "xrpl::DeleteAccount::preclaim : non-null account");
    if (!srcSle)
        return terNO_ACCOUNT;

    {
        // If an issuer has any issued NFTs resident in the ledger then it
        // cannot be deleted.
        if ((*srcSle)[~sfMintedNFTokens] != (*srcSle)[~sfBurnedNFTokens])
            return tecHAS_OBLIGATIONS;

        // If the account owns any NFTs it cannot be deleted.
        Keylet const first = keylet::nftokenPageMin(account);
        Keylet const last = keylet::nftokenPageMax(account);

        auto const cp = ctx.view.read(
            Keylet(ltNFTOKEN_PAGE, ctx.view.succ(first.key, last.key.next()).value_or(last.key)));
        if (cp)
            return tecHAS_OBLIGATIONS;
    }

    // We don't allow an account to be deleted if its sequence number
    // is within 256 of the current ledger.  This prevents replay of old
    // transactions if this account is resurrected after it is deleted.
    //
    // We look at the account's Sequence rather than the transaction's
    // Sequence in preparation for Tickets.
    if ((*srcSle)[sfSequence] + seqDelta > ctx.view.seq())
        return tecTOO_SOON;

    // When fixNFTokenRemint is enabled, we don't allow an account to be
    // deleted if <FirstNFTokenSequence + MintedNFTokens> is within 256 of the
    // current ledger. This is to prevent having duplicate NFTokenIDs after
    // account re-creation.
    //
    // Without this restriction, duplicate NFTokenIDs can be reproduced when
    // authorized minting is involved. Because when the minter mints a NFToken,
    // the issuer's sequence does not change. So when the issuer re-creates
    // their account and mints a NFToken, it is possible that the
    // NFTokenSequence of this NFToken is the same as the one that the
    // authorized minter minted in a previous ledger.
    if ((*srcSle)[~sfFirstNFTokenSequence].value_or(0) + (*srcSle)[~sfMintedNFTokens].value_or(0) +
            seqDelta >
        ctx.view.seq())
        return tecTOO_SOON;

    // Verify that the account does not own any objects that would prevent
    // the account from being deleted.
    Keylet const ownerDirKeylet{keylet::ownerDir(account)};
    if (dirIsEmpty(ctx.view, ownerDirKeylet))
        return tesSUCCESS;

    std::shared_ptr<SLE const> sleDirNode{};
    unsigned int uDirEntry{0};
    uint256 dirEntry{beast::kZero};

    // Account has no directory at all.  This _should_ have been caught
    // by the dirIsEmpty() check earlier, but it's okay to catch it here.
    if (!cdirFirst(ctx.view, ownerDirKeylet.key, sleDirNode, uDirEntry, dirEntry))
        return tesSUCCESS;

    std::int32_t deletableDirEntryCount{0};
    do
    {
        // Make sure any directory node types that we find are the kind
        // we can delete.
        auto const sleItem = ctx.view.read(keylet::child(dirEntry));
        if (!sleItem)
        {
            // Directory node has an invalid index.  Bail out.
            JLOG(ctx.j.fatal()) << "DeleteAccount: directory node in ledger " << ctx.view.seq()
                                << " has index to object that is missing: " << to_string(dirEntry);
            return tefBAD_LEDGER;
        }

        LedgerEntryType const nodeType{safeCast<LedgerEntryType>((*sleItem)[sfLedgerEntryType])};

        // A Sponsorship is deletable with its account only under AccountLeasing;
        // before it, a Sponsorship is an obligation as it always was.
        if (nonObligationDeleter(nodeType) == nullptr ||
            (nodeType == ltSPONSORSHIP && !ctx.view.rules().enabled(featureAccountLeasing)))
            return tecHAS_OBLIGATIONS;

        // We found a deletable directory entry.  Count it.  If we find too
        // many deletable directory entries then bail out.
        if (++deletableDirEntryCount > kMaxDeletableDirEntries)
            return tefTOO_BIG;

    } while (cdirNext(ctx.view, ownerDirKeylet.key, sleDirNode, uDirEntry, dirEntry));

    return tesSUCCESS;
}

TER
deleteDoApply(
    ApplyContext& applyCtx,
    STAmount const& accountBalance,
    AccountID const& account,
    AccountID const& dest)
{
    auto& view = applyCtx.view();
    STTx const tx = applyCtx.tx;
    beast::Journal j = applyCtx.journal;

    auto const srcSle = view.peek(keylet::account(account));
    XRPL_ASSERT(srcSle, "xrpl::deleteDoApply : non-null source account");

    if (!srcSle)
        return tefBAD_LEDGER;

    auto const destSle = view.peek(keylet::account(dest));
    XRPL_ASSERT(destSle, "xrpl::deleteDoApply : non-null destination account");

    if (!destSle)
        return tefBAD_LEDGER;

    if (tx.isFieldPresent(sfCredentialIDs))
    {
        if (auto err = verifyDepositPreauth(tx, view, account, dest, destSle, j);
            !isTesSuccess(err))
            return err;
    }

    Keylet const ownerDirKeylet{keylet::ownerDir(account)};
    auto const ter = cleanupOnAccountDelete(
        view,
        ownerDirKeylet,
        [&](LedgerEntryType nodeType,
            uint256 const& dirEntry,
            std::shared_ptr<SLE>& sleItem) -> std::pair<TER, SkipEntry> {
            if (auto deleter = nonObligationDeleter(nodeType))
            {
                TER const result{deleter(applyCtx.registry, view, account, dirEntry, sleItem, j)};

                return {result, SkipEntry::No};
            }

            UNREACHABLE(
                "xrpl::deleteDoApply : undeletable item not found "
                "in preclaim");
            JLOG(j.error()) << "DeleteAccount undeletable item not "
                               "found in preclaim.";
            return {tecHAS_OBLIGATIONS, SkipEntry::No};
        },
        j);
    if (ter != tesSUCCESS)
        return ter;

    // Transfer any XRP remaining after the fee is paid to the destination:
    (*destSle)[sfBalance] = (*destSle)[sfBalance] + accountBalance;
    (*srcSle)[sfBalance] = (*srcSle)[sfBalance] - accountBalance;
    applyCtx.deliver(accountBalance);

    // DA: Pseudo accounts can have 0 balance, so we skip this assert.
    // FIX FIX FIX: DA FIX
    // XRPL_ASSERT(
    //     (*srcSle)[sfBalance] == XRPAmount(0),
    //     "xrpl::deleteDoApply : source balance is zero");

    // If there's still an owner directory associated with the source account
    // delete it.
    if (view.exists(ownerDirKeylet) && !view.emptyDirDelete(ownerDirKeylet))
    {
        JLOG(j.error()) << "DeleteAccount cannot delete root dir node of " << toBase58(account);
        return tecHAS_OBLIGATIONS;
    }

    // Re-arm the password change fee if we can and need to.
    if (accountBalance > XRPAmount(0) && (*destSle).isFlag(lsfPasswordSpent))
        (*destSle).clearFlag(lsfPasswordSpent);

    view.update(destSle);
    view.erase(srcSle);

    return tesSUCCESS;
}

}  // namespace xrpl
