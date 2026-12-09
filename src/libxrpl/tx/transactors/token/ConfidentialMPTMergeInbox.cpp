#include <xrpl/tx/transactors/token/ConfidentialMPTMergeInbox.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/ConfidentialTransfer.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LatticeConfidential.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <cstring>
#include <memory>
#include <optional>
#include <utility>

namespace xrpl {

namespace {

// The refresh's encryption from its two fields: c and the holder's part,
// then the issuer's part.
std::optional<lattice::Encryption>
latticeRefreshEncryption(STTx const& tx)
{
    auto const holder = tx[sfHolderEncryptedAmount];
    auto const issuer = tx[sfIssuerEncryptedAmount];
    Buffer joined(holder.size() + issuer.size());
    std::memcpy(joined.data(), holder.data(), holder.size());
    std::memcpy(joined.data() + holder.size(), issuer.data(), issuer.size());
    return lattice::decodeEncryption(joined, lattice::kRefreshParts);
}

// Under ConfidentialTransferLattice, with a refresh: the spending plus the
// inbox decrypts to a balance of 32 bits, and the refresh encrypts it again
// to the holder and the issuer.
TER
latticeRefreshPreclaim(PreclaimContext const& ctx, SLE const& issuance, SLE const& mptoken)
{
    auto const holderKey = readLatticeKey(mptoken, sfHolderEncryptionKey);
    auto const issuerKey = readLatticeKey(issuance, sfIssuerEncryptionKey);
    auto const spending = readLatticeCiphertext(mptoken, sfConfidentialBalanceSpending);
    auto const inbox = readLatticeCiphertext(mptoken, sfConfidentialBalanceInbox);
    if (!holderKey || !issuerKey || !spending || !inbox)
        return tecNO_PERMISSION;

    auto const refresh = latticeRefreshEncryption(ctx.tx);
    if (!refresh)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const context = getRefreshContextHash(
        ctx.tx[sfAccount],
        ctx.tx[sfMPTokenIssuanceID],
        ctx.tx.getSeqProxy().value(),
        mptoken[~sfConfidentialBalanceVersion].value_or(0));
    if (!lattice::verifyRefresh(
            ctx.tx[sfZKProof],
            context,
            *holderKey,
            *issuerKey,
            lattice::add(*spending, *inbox),
            *refresh))
        return tecBAD_PROOF;

    return tesSUCCESS;
}

}  // namespace

NotTEC
ConfidentialMPTMergeInbox::preflight(PreflightContext const& ctx)
{
    // issuer cannot merge
    if (MPTIssue(ctx.tx[sfMPTokenIssuanceID]).getIssuer() == ctx.tx[sfAccount])
        return temMALFORMED;

    if (!ctx.rules.enabled(featureConfidentialTransferLattice))
    {
        return refuseFields(
            ctx.tx, {&sfHolderEncryptedAmount, &sfIssuerEncryptedAmount, &sfZKProof});
    }

    // A refresh carries all three fields; a merge carries none.
    bool const holder = ctx.tx.isFieldPresent(sfHolderEncryptedAmount);
    if (ctx.tx.isFieldPresent(sfIssuerEncryptedAmount) != holder ||
        ctx.tx.isFieldPresent(sfZKProof) != holder)
        return temMALFORMED;

    if (!holder)
        return tesSUCCESS;

    if (ctx.tx[sfHolderEncryptedAmount].size() != kLatticeCiphertextLength ||
        ctx.tx[sfIssuerEncryptedAmount].size() != kLatticePartLength ||
        !latticeRefreshEncryption(ctx.tx))
        return temBAD_CIPHERTEXT;

    if (!isLatticeProofLength(ctx.tx[sfZKProof]))
        return temMALFORMED;

    return tesSUCCESS;
}

XRPAmount
ConfidentialMPTMergeInbox::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    return Transactor::calculateBaseFee(
        view,
        tx,
        view.rules().enabled(featureConfidentialTransferLattice) && tx.isFieldPresent(sfZKProof)
            ? kLatticeFeeMultiplier
            : kConfidentialFeeMultiplier);
}

TER
ConfidentialMPTMergeInbox::preclaim(PreclaimContext const& ctx)
{
    auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(ctx.tx[sfMPTokenIssuanceID]));
    if (!sleIssuance)
        return tecOBJECT_NOT_FOUND;

    if (!sleIssuance->isFlag(lsfMPTCanHoldConfidentialBalance))
        return tecNO_PERMISSION;

    // already checked in preflight, but should also check that issuer on the
    // issuance isn't the account either
    if (sleIssuance->getAccountID(sfIssuer) == ctx.tx[sfAccount])
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTMergeInbox::preclaim : issuer derived from the MPT ID must "
            "match the ledger's stored issuer");
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto const sleMptoken =
        ctx.view.read(keylet::mptoken(ctx.tx[sfMPTokenIssuanceID], ctx.tx[sfAccount]));
    if (!sleMptoken)
        return tecOBJECT_NOT_FOUND;

    if (!sleMptoken->isFieldPresent(sfConfidentialBalanceInbox) ||
        !sleMptoken->isFieldPresent(sfConfidentialBalanceSpending) ||
        !sleMptoken->isFieldPresent(sfHolderEncryptionKey))
    {
        return tecNO_PERMISSION;
    }

    // Check lock
    auto const account = ctx.tx[sfAccount];
    MPTIssue const mptIssue(ctx.tx[sfMPTokenIssuanceID]);
    if (auto const ter = checkFrozen(ctx.view, account, mptIssue); !isTesSuccess(ter))
        return ter;

    // Check auth
    if (auto const ter = requireAuth(ctx.view, mptIssue, account); !isTesSuccess(ter))
        return ter;

    if (ctx.view.rules().enabled(featureConfidentialTransferLattice))
    {
        if (ctx.tx.isFieldPresent(sfZKProof))
            return latticeRefreshPreclaim(ctx, *sleIssuance, *sleMptoken);

        if (!readLatticeCiphertext(*sleMptoken, sfConfidentialBalanceSpending) ||
            !readLatticeCiphertext(*sleMptoken, sfConfidentialBalanceInbox))
            return tecNO_PERMISSION;
    }

    return tesSUCCESS;
}

TER
ConfidentialMPTMergeInbox::doApply()
{
    auto const mptIssuanceID = ctx_.tx[sfMPTokenIssuanceID];
    auto const sleMptoken = view().peek(keylet::mptoken(mptIssuanceID, accountID_));
    if (!sleMptoken)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTMergeInbox::doApply : preclaim already validated the "
            "MPToken exists");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // sanity check
    if (!sleMptoken->isFieldPresent(sfConfidentialBalanceSpending) ||
        !sleMptoken->isFieldPresent(sfConfidentialBalanceInbox) ||
        !sleMptoken->isFieldPresent(sfHolderEncryptionKey))
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTMergeInbox::doApply : preclaim already validated these "
            "fields are present");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (view().rules().enabled(featureConfidentialTransferLattice))
    {
        auto const spending = readLatticeCiphertext(*sleMptoken, sfConfidentialBalanceSpending);
        auto const inbox = readLatticeCiphertext(*sleMptoken, sfConfidentialBalanceInbox);
        auto const refresh =
            ctx_.tx.isFieldPresent(sfZKProof) ? latticeRefreshEncryption(ctx_.tx) : std::nullopt;
        if (!spending || !inbox || (ctx_.tx.isFieldPresent(sfZKProof) && !refresh))
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::ConfidentialMPTMergeInbox::doApply : preclaim already decoded the "
                "balances and the refresh");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        if (refresh)
        {
            // Fresh ciphertexts of the same balance: the counter starts again.
            writeLatticeCiphertext(
                *sleMptoken, sfConfidentialBalanceSpending, lattice::partOf(*refresh, 0));
            writeLatticeCiphertext(
                *sleMptoken, sfIssuerEncryptedBalance, lattice::partOf(*refresh, 1));
            (*sleMptoken)[sfConfidentialAdds] = 1;
        }
        else
        {
            // The counter already holds every add to the inbox, so a merge adds
            // none.
            writeLatticeCiphertext(
                *sleMptoken, sfConfidentialBalanceSpending, lattice::add(*spending, *inbox));
        }
        writeLatticeCiphertext(*sleMptoken, sfConfidentialBalanceInbox, lattice::zeroTransfer());
        incrementConfidentialVersion(*sleMptoken);

        view().update(sleMptoken);
        return tesSUCCESS;
    }

    // Merge inbox into spending: spending = spending + inbox
    // This allows holder to use received funds. Without merging, incoming
    // transfers sit in inbox and cannot be spent or converted back.
    auto sum = homomorphicAdd(
        (*sleMptoken)[sfConfidentialBalanceSpending], (*sleMptoken)[sfConfidentialBalanceInbox]);
    if (!sum)
    {
        // LCOV_EXCL_START
        JLOG(ctx_.journal.error())
            << "ConfidentialMPTMergeInbox failed homomorphic add for inbox merge.";
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    (*sleMptoken)[sfConfidentialBalanceSpending] = std::move(*sum);

    // Reset inbox to encrypted zero. Must use canonical zero encryption
    // (deterministic ciphertext) so the ledger state is reproducible.
    auto zeroEncryption =
        encryptCanonicalZeroAmount((*sleMptoken)[sfHolderEncryptionKey], accountID_, mptIssuanceID);

    if (!zeroEncryption)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTMergeInbox::doApply : canonical zero encryption cannot fail "
            "for an already-valid holder public key");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    (*sleMptoken)[sfConfidentialBalanceInbox] = std::move(*zeroEncryption);

    incrementConfidentialVersion(*sleMptoken);

    view().update(sleMptoken);
    return tesSUCCESS;
}

void
ConfidentialMPTMergeInbox::visitInvariantEntry(
    bool,
    std::shared_ptr<SLE const> const&,
    std::shared_ptr<SLE const> const&)
{
}

bool
ConfidentialMPTMergeInbox::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
