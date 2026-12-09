#include <xrpl/tx/transactors/token/ConfidentialMPTClawback.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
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

#include <cstdint>
#include <memory>
#include <utility>

namespace xrpl {

namespace {

// Under ConfidentialTransferLattice, sfZKProof is the proof followed by the
// message the mirror decrypts to, one byte a coefficient.
Slice
latticeProofPart(Slice field)
{
    return field.substr(0, field.size() - kLatticeMessageLength);
}

Slice
latticeMessagePart(Slice field)
{
    return field.substr(field.size() - kLatticeMessageLength);
}

}  // namespace

NotTEC
ConfidentialMPTClawback::preflight(PreflightContext const& ctx)
{
    auto const account = ctx.tx[sfAccount];

    // Only issuer can clawback
    if (account != MPTIssue(ctx.tx[sfMPTokenIssuanceID]).getIssuer())
        return temMALFORMED;

    // Cannot clawback from self
    if (account == ctx.tx[sfHolder])
        return temMALFORMED;

    // Check invalid claw amount
    auto const clawAmount = ctx.tx[sfMPTAmount];
    if (clawAmount == 0 || clawAmount > kMaxMpTokenAmount)
        return temBAD_AMOUNT;

    if (ctx.rules.enabled(featureConfidentialTransferLattice))
    {
        if (clawAmount > kLatticeMaxAmount)
            return temBAD_AMOUNT;

        auto const field = ctx.tx[sfZKProof];
        if (field.size() <= kLatticeMessageLength || !isLatticeProofLength(latticeProofPart(field)))
            return temMALFORMED;

        // Each coefficient in [0, 2t]: one more than 2t could decrypt like a
        // coefficient 2t + 2 lower and claw back a wrong amount.
        auto const message = lattice::decodeMessage(latticeMessagePart(field));
        if (!message)
            return temMALFORMED;

        if (lattice::messageValue(*message) != static_cast<std::int64_t>(clawAmount))
            return temBAD_AMOUNT;

        return tesSUCCESS;
    }

    // Verify proof length
    if (ctx.tx[sfZKProof].length() != kEcClawbackProofLength)
        return temMALFORMED;

    return tesSUCCESS;
}

XRPAmount
ConfidentialMPTClawback::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    return Transactor::calculateBaseFee(
        view,
        tx,
        view.rules().enabled(featureConfidentialTransferLattice) ? kLatticeFeeMultiplier
                                                                 : kConfidentialFeeMultiplier);
}

TER
ConfidentialMPTClawback::preclaim(PreclaimContext const& ctx)
{
    // Check if sender account exists
    auto const account = ctx.tx[sfAccount];
    if (!ctx.view.exists(keylet::account(account)))
        return terNO_ACCOUNT;

    // Check if holder account exists
    auto const holder = ctx.tx[sfHolder];
    if (!ctx.view.exists(keylet::account(holder)))
        return tecNO_TARGET;

    // Check if MPT issuance exists
    auto const mptIssuanceID = ctx.tx[sfMPTokenIssuanceID];
    auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(mptIssuanceID));
    if (!sleIssuance)
        return tecOBJECT_NOT_FOUND;

    // Sanity check: account must be the same as issuer
    if (sleIssuance->getAccountID(sfIssuer) != account)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTClawback::preclaim : preflight already validated the "
            "submitter is the issuer");
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Check if issuance has issuer ElGamal public key
    if (!sleIssuance->isFieldPresent(sfIssuerEncryptionKey))
        return tecNO_PERMISSION;

    // Check if clawback is allowed
    if (!sleIssuance->isFlag(lsfMPTCanClawback))
        return tecNO_PERMISSION;

    // Check if issuance allows confidential transfer
    if (!sleIssuance->isFlag(lsfMPTCanHoldConfidentialBalance))
        return tecNO_PERMISSION;

    // Check holder's MPToken
    auto const sleHolderMPToken = ctx.view.read(keylet::mptoken(mptIssuanceID, holder));
    if (!sleHolderMPToken)
        return tecOBJECT_NOT_FOUND;

    // Check if holder has confidential balances to claw back
    if (!sleHolderMPToken->isFieldPresent(sfIssuerEncryptedBalance))
        return tecNO_PERMISSION;

    // Check if Holder has ElGamal public Key
    if (!sleHolderMPToken->isFieldPresent(sfHolderEncryptionKey))
        return tecNO_PERMISSION;

    // Sanity check: claw amount can not exceed confidential outstanding amount
    // or total outstanding amount (prevents underflow in doApply)
    auto const amount = ctx.tx[sfMPTAmount];
    if (amount > (*sleIssuance)[~sfConfidentialOutstandingAmount].value_or(0) ||
        amount > (*sleIssuance)[sfOutstandingAmount])
        return tecINSUFFICIENT_FUNDS;

    auto const contextHash =
        getClawbackContextHash(account, mptIssuanceID, ctx.tx.getSeqProxy().value(), holder);

    if (ctx.view.rules().enabled(featureConfidentialTransferLattice))
    {
        auto const issuerKey = readLatticeKey(*sleIssuance, sfIssuerEncryptionKey);
        auto const mirror = readLatticeCiphertext(*sleHolderMPToken, sfIssuerEncryptedBalance);
        if (!issuerKey || !mirror)
            return tecNO_PERMISSION;

        auto const field = ctx.tx[sfZKProof];
        auto const message = lattice::decodeMessage(latticeMessagePart(field));
        if (!message)
            return tecINTERNAL;  // LCOV_EXCL_LINE

        if (!lattice::verifyClawback(
                latticeProofPart(field), contextHash, *issuerKey, *mirror, *message))
            return tecBAD_PROOF;

        return tesSUCCESS;
    }

    // Verify the revealed confidential amount by the issuer matches the exact
    // confidential balance of the holder.
    return verifyClawbackProof(
        amount,
        ctx.tx[sfZKProof],
        (*sleIssuance)[sfIssuerEncryptionKey],
        (*sleHolderMPToken)[sfIssuerEncryptedBalance],
        contextHash);
}

TER
ConfidentialMPTClawback::doApply()
{
    auto const mptIssuanceID = ctx_.tx[sfMPTokenIssuanceID];
    auto const holder = ctx_.tx[sfHolder];

    auto const sleIssuance = view().peek(keylet::mptokenIssuance(mptIssuanceID));
    auto const sleHolderMPToken = view().peek(keylet::mptoken(mptIssuanceID, holder));

    if (!sleIssuance || !sleHolderMPToken)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTClawback::doApply : preclaim already validated these "
            "objects exist");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto const clawAmount = ctx_.tx[sfMPTAmount];

    if (view().rules().enabled(featureConfidentialTransferLattice))
    {
        writeLatticeCiphertext(
            *sleHolderMPToken, sfConfidentialBalanceSpending, lattice::zeroBalance());
        writeLatticeCiphertext(
            *sleHolderMPToken, sfConfidentialBalanceInbox, lattice::zeroTransfer());
        writeLatticeCiphertext(*sleHolderMPToken, sfIssuerEncryptedBalance, lattice::zeroBalance());
        (*sleHolderMPToken)[sfConfidentialAdds] = 0;
        incrementConfidentialVersion(*sleHolderMPToken);

        if (view().rules().enabled(featureConfidentialMPTKeyRotation))
            setMirrorsCurrent(*sleIssuance, *sleHolderMPToken);

        auto const coa = (*sleIssuance)[sfConfidentialOutstandingAmount];
        auto const oa = (*sleIssuance)[sfOutstandingAmount];
        if (clawAmount > coa || clawAmount > oa)
            return tecINTERNAL;  // LCOV_EXCL_LINE
        (*sleIssuance)[sfConfidentialOutstandingAmount] = coa - clawAmount;
        (*sleIssuance)[sfOutstandingAmount] = oa - clawAmount;

        view().update(sleHolderMPToken);
        view().update(sleIssuance);
        return tesSUCCESS;
    }

    auto const holderPubKey = (*sleHolderMPToken)[sfHolderEncryptionKey];
    auto const issuerPubKey = (*sleIssuance)[sfIssuerEncryptionKey];

    // After clawback, the balance should be encrypted zero.
    auto const encZeroForHolder = encryptCanonicalZeroAmount(holderPubKey, holder, mptIssuanceID);
    if (!encZeroForHolder)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTClawback::doApply : canonical zero encryption cannot fail "
            "for an already-valid holder public key");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto encZeroForIssuer = encryptCanonicalZeroAmount(issuerPubKey, holder, mptIssuanceID);
    if (!encZeroForIssuer)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTClawback::doApply : canonical zero encryption cannot fail "
            "for an already-valid issuer public key");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Set holder's confidential balances to encrypted zero
    (*sleHolderMPToken)[sfConfidentialBalanceInbox] = *encZeroForHolder;
    (*sleHolderMPToken)[sfConfidentialBalanceSpending] = *encZeroForHolder;
    (*sleHolderMPToken)[sfIssuerEncryptedBalance] = std::move(*encZeroForIssuer);
    incrementConfidentialVersion(*sleHolderMPToken);

    if (sleHolderMPToken->isFieldPresent(sfAuditorEncryptedBalance))
    {
        // Sanity check: the issuance must have an auditor public key if
        // auditing is enabled.
        if (!sleIssuance->isFieldPresent(sfAuditorEncryptionKey))
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::ConfidentialMPTClawback::doApply : the holder's auditor balance implies "
                "the issuance has an auditor public key");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        auto const auditorPubKey = (*sleIssuance)[sfAuditorEncryptionKey];

        auto encZeroForAuditor = encryptCanonicalZeroAmount(auditorPubKey, holder, mptIssuanceID);

        if (!encZeroForAuditor)
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::ConfidentialMPTClawback::doApply : canonical zero encryption cannot "
                "fail for an already-valid auditor public key");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        (*sleHolderMPToken)[sfAuditorEncryptedBalance] = std::move(*encZeroForAuditor);
    }

    // Allow clawback on stale mirrors since the issuer can still generate the
    // proof using the corresponding stale private key. The mirrors are updated
    // to the current epoch during execution.
    if (view().rules().enabled(featureConfidentialMPTKeyRotation))
        setMirrorsCurrent(*sleIssuance, *sleHolderMPToken);

    // Decrease Global Confidential Outstanding Amount
    auto const oldCOA = (*sleIssuance)[sfConfidentialOutstandingAmount];
    if (clawAmount > oldCOA)
        return tecINTERNAL;  // LCOV_EXCL_LINE
    (*sleIssuance)[sfConfidentialOutstandingAmount] = oldCOA - clawAmount;

    // Decrease Global Total Outstanding Amount
    auto const oldOA = (*sleIssuance)[sfOutstandingAmount];
    if (clawAmount > oldOA)
        return tecINTERNAL;  // LCOV_EXCL_LINE
    (*sleIssuance)[sfOutstandingAmount] = oldOA - clawAmount;

    view().update(sleHolderMPToken);
    view().update(sleIssuance);

    return tesSUCCESS;
}

void
ConfidentialMPTClawback::visitInvariantEntry(
    bool,
    std::shared_ptr<SLE const> const&,
    std::shared_ptr<SLE const> const&)
{
}

bool
ConfidentialMPTClawback::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
