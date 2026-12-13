#include <xrpl/tx/transactors/account/AccountDelete.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/entries/DepositPreauthEntry.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/LeaseHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/transactors/DeleteUtils.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace xrpl {
bool
AccountDelete::checkExtraFeatures(PreflightContext const& ctx)
{
    return !ctx.tx.isFieldPresent(sfCredentialIDs) || ctx.rules.enabled(featureCredentials);
}

NotTEC
AccountDelete::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfAccount] == ctx.tx[sfDestination])
    {
        // An account cannot be deleted and give itself the resulting XRP.
        return temDST_IS_SRC;
    }

    if (auto const err = credentials::checkFields(ctx.tx, ctx.rules, ctx.j); !isTesSuccess(err))
        return err;

    return tesSUCCESS;
}

XRPAmount
AccountDelete::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    // The fee required for AccountDelete is one owner reserve.
    return calculateOwnerReserveFee(view, tx);
}

TER
checkAccountDeletable(
    ReadView const& view,
    SLE::ConstRef sleAccount,
    AccountID const& dst,
    beast::Journal j)
{
    AccountID const account = sleAccount->getAccountID(sfAccount);

    // If an issuer has any issued NFTs resident in the ledger then it
    // cannot be deleted.
    if ((*sleAccount)[~sfMintedNFTokens] != (*sleAccount)[~sfBurnedNFTokens])
        return tecHAS_OBLIGATIONS;

    // If the account owns any NFTs it cannot be deleted.
    Keylet const first = keylet::nftokenPageMin(account);
    Keylet const last = keylet::nftokenPageMax(account);

    auto const cp =
        view.read(Keylet(ltNFTOKEN_PAGE, view.succ(first.key, last.key.next()).value_or(last.key)));
    if (cp)
        return tecHAS_OBLIGATIONS;

    // A sponsored account may only pay its residual XRP to its own sponsor. A
    // leased account's sponsor is a pseudo-account, which takes no payment, so
    // the account acting for it receives the residual instead.
    if (sleAccount->isFieldPresent(sfSponsor))
    {
        auto const sponsorID = sleAccount->getAccountID(sfSponsor);
        if (dst != leaseActingSponsor(view, sponsorID).value_or(sponsorID))
            return tecNO_SPONSOR_PERMISSION;
    }
    // An account that is sponsoring others cannot be deleted.
    if (sleAccount->isFieldPresent(sfSponsoringOwnerCount) ||
        sleAccount->isFieldPresent(sfSponsoringAccountCount))
        return tecHAS_OBLIGATIONS;

    // A validator's on-chain manifest has no owner directory entry: the
    // account's sfManifestID is its only link, so the account must stay.
    if (view.rules().enabled(featureOnChainManifests) && sleAccount->isFieldPresent(sfManifestID))
        return tecHAS_OBLIGATIONS;

    // We don't allow an account to be deleted if its sequence number
    // is within 256 of the current ledger.  This prevents replay of old
    // transactions if this account is resurrected after it is deleted.
    //
    // We look at the account's Sequence rather than the transaction's
    // Sequence in preparation for Tickets.
    static constexpr std::uint32_t kSeqDelta{255};
    if ((*sleAccount)[sfSequence] + kSeqDelta > view.seq())
        return tecTOO_SOON;

    // We don't allow an account to be deleted if
    // <FirstNFTokenSequence + MintedNFTokens> is within 256 of the
    // current ledger. This is to prevent having duplicate NFTokenIDs after
    // account re-creation.
    //
    // Without this restriction, duplicate NFTokenIDs can be reproduced when
    // authorized minting is involved. Because when the minter mints a NFToken,
    // the issuer's sequence does not change. So when the issuer re-creates
    // their account and mints a NFToken, it is possible that the
    // NFTokenSequence of this NFToken is the same as the one that the
    // authorized minter minted in a previous ledger.
    if ((*sleAccount)[~sfFirstNFTokenSequence].value_or(0) +
            (*sleAccount)[~sfMintedNFTokens].value_or(0) + kSeqDelta >
        view.seq())
        return tecTOO_SOON;

    // Verify that the account does not own any objects that would prevent
    // the account from being deleted.
    Keylet const ownerDirKeylet{keylet::ownerDir(account)};
    if (dirIsEmpty(view, ownerDirKeylet))
        return tesSUCCESS;

    SLE::const_pointer sleDirNode{};
    unsigned int uDirEntry{0};
    UInt256 dirEntry{beast::kZero};

    // Account has no directory at all.  This _should_ have been caught
    // by the dirIsEmpty() check earlier, but it's okay to catch it here.
    if (!cdirFirst(view, ownerDirKeylet.key, sleDirNode, uDirEntry, dirEntry))
        return tesSUCCESS;

    std::uint32_t deletableDirEntryCount{0};
    do
    {
        // Make sure any directory node types that we find are the kind
        // we can delete.
        auto sleItem = view.read(keylet::child(dirEntry));
        if (!sleItem)
        {
            // Directory node has an invalid index.  Bail out.
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "AccountDelete: directory node in ledger " << view.seq()
                            << " has index to object that is missing: " << to_string(dirEntry);
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }

        LedgerEntryType const nodeType{safeCast<LedgerEntryType>((*sleItem)[sfLedgerEntryType])};

        // A Sponsorship is deletable with its account only under AccountLeasing;
        // before it, a Sponsorship is an obligation as it always was.
        if (nonObligationDeleter(nodeType) == nullptr ||
            (nodeType == ltSPONSORSHIP && !view.rules().enabled(featureAccountLeasing)))
            return tecHAS_OBLIGATIONS;

        // We found a deletable directory entry.  Count it.  If we find too
        // many deletable directory entries then bail out.
        if (++deletableDirEntryCount > kMaxDeletableDirEntries)
            return tefTOO_BIG;

    } while (cdirNext(view, ownerDirKeylet.key, sleDirNode, uDirEntry, dirEntry));

    return tesSUCCESS;
}

TER
applyAccountDelete(ApplyContext& ctx, SLE::pointer src, SLE::pointer dst, beast::Journal j)
{
    auto& view = ctx.view();
    AccountID const accountID = src->getAccountID(sfAccount);

    Keylet const ownerDirKeylet{keylet::ownerDir(accountID)};
    auto const ter = cleanupOnAccountDelete(
        view,
        ownerDirKeylet,
        [&](LedgerEntryType nodeType,
            UInt256 const& dirEntry,
            SLE::pointer& sleItem) -> std::pair<TER, SkipEntry> {
            if (auto deleter = nonObligationDeleter(nodeType))
            {
                TER const result{deleter(ctx.registry, view, accountID, dirEntry, sleItem, j)};

                return {result, SkipEntry::No};
            }

            // LCOV_EXCL_START
            UNREACHABLE("xrpl::applyAccountDelete : undeletable item not found in preclaim");
            JLOG(j.error()) << "AccountDelete undeletable item not found in preclaim.";
            return {tecHAS_OBLIGATIONS, SkipEntry::No};
            // LCOV_EXCL_STOP
        },
        j);
    if (!isTesSuccess(ter))
        return ter;

    // Transfer any XRP remaining after the fee is paid to the destination:
    auto const remainingBalance = src->getFieldAmount(sfBalance).xrp();
    (*dst)[sfBalance] = (*dst)[sfBalance] + remainingBalance;
    (*src)[sfBalance] = (*src)[sfBalance] - remainingBalance;
    ctx.deliver(remainingBalance);

    if (src->isFieldPresent(sfSponsor))
    {
        auto const sponsorID = src->getAccountID(sfSponsor);
        auto sponsorSle = view.peek(keylet::account(sponsorID));

        if (!sponsorSle)
            return tefINTERNAL;  // LCOV_EXCL_LINE

        auto const sponsoringAccountCount = sponsorSle->getFieldU32(sfSponsoringAccountCount);

        XRPL_ASSERT(
            sponsoringAccountCount != 0,
            "xrpl::applyAccountDelete : sponsoring account count is present");
        if (sponsoringAccountCount == 0)
        {
            // sanity check
            // Since sfSponsoringAccountCount is set to soeDEFAULT, the field will not be
            // present with a value of 0.
            return tefINTERNAL;  // LCOV_EXCL_LINE
        }
        sponsorSle->at(sfSponsoringAccountCount) = sponsoringAccountCount - 1;
        view.update(sponsorSle);

        // Following line might look redundant, but without it, sfSponsor
        // would end up remaining in after-ltAccountRoot during the
        // InvariantCheck.
        src->makeFieldAbsent(sfSponsor);
    }

    XRPL_ASSERT(
        (*src)[sfBalance] == XRPAmount(0), "xrpl::applyAccountDelete : source balance is zero");

    // If there's still an owner directory associated with the source account
    // delete it.
    if (view.exists(ownerDirKeylet) && !view.emptyDirDelete(ownerDirKeylet))
    {
        JLOG(j.error()) << "AccountDelete cannot delete root dir node of " << toBase58(accountID);
        return tecHAS_OBLIGATIONS;
    }

    // Re-arm the password change fee if we can and need to.
    if (remainingBalance > XRPAmount(0) && dst->isFlag(lsfPasswordSpent))
        dst->clearFlag(lsfPasswordSpent);

    view.update(dst);
    view.erase(src);

    return tesSUCCESS;
}

TER
AccountDelete::preclaim(PreclaimContext const& ctx)
{
    AccountID const account{ctx.tx[sfAccount]};
    AccountID const dst{ctx.tx[sfDestination]};

    auto const sleDst = ctx.view.read(keylet::account(dst));

    if (!sleDst)
        return tecNO_DST;

    if (sleDst->isFlag(lsfRequireDestTag) && !ctx.tx[~sfDestinationTag])
        return tecDST_TAG_NEEDED;

    // If credentials are provided - check them anyway
    if (auto const err = credentials::valid(ctx.tx, ctx.view, account, ctx.j); !isTesSuccess(err))
        return err;

    // if credentials then postpone auth check to doApply, to check for expired
    // credentials
    if (!ctx.tx.isFieldPresent(sfCredentialIDs))
    {
        // Check whether the destination account requires deposit authorization.
        // This also checks if destination is a pseudo-account, since pseudo-accounts have the
        // lsfDepositAuth flag set by default
        if (sleDst->isFlag(lsfDepositAuth))
        {
            if (!DepositPreauthEntryR(dst, account, ctx.view))
                return tecNO_PERMISSION;
        }
    }

    auto const sleAccount = ctx.view.read(keylet::account(account));
    XRPL_ASSERT(sleAccount, "xrpl::AccountDelete::preclaim : non-null account");
    if (!sleAccount)
        return terNO_ACCOUNT;

    return checkAccountDeletable(ctx.view, sleAccount, dst, ctx.j);
}

TER
AccountDelete::doApply()
{
    auto const src = view().peek(keylet::account(accountID_));
    XRPL_ASSERT(src, "xrpl::AccountDelete::doApply : non-null source account");

    auto const dstID = ctx_.tx[sfDestination];
    auto const dst = view().peek(keylet::account(dstID));
    XRPL_ASSERT(dst, "xrpl::AccountDelete::doApply : non-null destination account");

    if (!src || !dst)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    if (ctx_.tx.isFieldPresent(sfCredentialIDs))
    {
        if (auto err =
                verifyDepositPreauth(ctx_.tx, ctx_.view(), accountID_, dstID, dst, ctx_.journal);
            !isTesSuccess(err))
            return err;
    }

    return applyAccountDelete(ctx_, src, dst, j_);
}

void
AccountDelete::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
AccountDelete::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

}  // namespace xrpl
