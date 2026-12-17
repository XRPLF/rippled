#include <xrpl/tx/transactors/token/ConfidentialMPTMigrate.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/ConfidentialTransfer.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LatticeConfidential.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <rs_migrate_cxxbridge/lib.h>

#include <cstddef>
#include <initializer_list>
#include <memory>

namespace xrpl {

namespace {

// An MPToken holds an EC balance that did not move: an EC key and two EC
// ciphertexts. A lattice value has another length, so it is not one of these.
bool
holdsEcBalance(SLE const& mptoken)
{
    auto const isEc = [&mptoken](SF_VL const& field, std::size_t length, auto const& isValid) {
        return mptoken.isFieldPresent(field) && mptoken[field].size() == length &&
            isValid(mptoken[field]);
    };
    return isEc(sfHolderEncryptionKey, kEcPubKeyLength, isValidCompressedECPoint) &&
        isEc(sfConfidentialBalanceSpending, kEcGamalEncryptedTotalLength, isValidCiphertext) &&
        isEc(sfConfidentialBalanceInbox, kEcGamalEncryptedTotalLength, isValidCiphertext);
}

}  // namespace

bool
ConfidentialMPTMigrate::checkExtraFeatures(PreflightContext const& ctx)
{
    return ctx.rules.enabled(featureConfidentialTransferLattice);
}

NotTEC
ConfidentialMPTMigrate::preflight(PreflightContext const& ctx)
{
    // The issuer holds no confidential balance.
    if (MPTIssue(ctx.tx[sfMPTokenIssuanceID]).getIssuer() == ctx.tx[sfAccount])
        return temMALFORMED;

    if (!readLatticeKey(ctx.tx, sfHolderEncryptionKey))
        return temMALFORMED;

    // The total length decodeEncryption checks fixes the holder's length.
    if (ctx.tx[sfIssuerEncryptedAmount].size() != kLatticePartLength ||
        !readLatticeEncryption(ctx.tx, {&sfHolderEncryptedAmount, &sfIssuerEncryptedAmount}))
        return temBAD_CIPHERTEXT;

    // The receipt, then the register proof of the new key.
    auto const proofLength = ctx.tx[sfZKProof].size();
    if (proofLength <= kMigrateReceiptLength ||
        proofLength > kMigrateReceiptLength + kLatticeMaxProofLength)
        return temMALFORMED;

    return tesSUCCESS;
}

XRPAmount
ConfidentialMPTMigrate::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    return Transactor::calculateBaseFee(view, tx, kLatticeFeeMultiplier);
}

TER
ConfidentialMPTMigrate::preclaim(PreclaimContext const& ctx)
{
    auto const account = ctx.tx[sfAccount];
    auto const issuanceID = ctx.tx[sfMPTokenIssuanceID];

    auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(issuanceID));
    if (!sleIssuance)
        return tecOBJECT_NOT_FOUND;

    // The issuer sets its lattice key first.
    auto const issuerKey = readLatticeKey(*sleIssuance, sfIssuerEncryptionKey);
    if (!sleIssuance->isFlag(lsfMPTCanHoldConfidentialBalance) || !issuerKey)
        return tecNO_PERMISSION;

    auto const sleMptoken = ctx.view.read(keylet::mptoken(issuanceID, account));
    if (!sleMptoken)
        return tecOBJECT_NOT_FOUND;

    // No EC balance, or it moved already.
    if (!holdsEcBalance(*sleMptoken))
        return tecNO_PERMISSION;

    MPTIssue const mptIssue{issuanceID};
    if (auto const ter = checkFrozen(ctx.view, account, mptIssue); !isTesSuccess(ter))
        return ter;

    if (auto const ter = requireAuth(ctx.view, mptIssue, account); !isTesSuccess(ter))
        return ter;

    Slice const proof = ctx.tx[sfZKProof];
    Slice const receipt{proof.data(), kMigrateReceiptLength};
    Slice const registerProof{
        proof.data() + kMigrateReceiptLength, proof.size() - kMigrateReceiptLength};

    // A key with a large error lets its owner create value, so the new key
    // needs the same proof as a key that a Convert registers.
    auto const holderKey = readLatticeKey(ctx.tx, sfHolderEncryptionKey);
    auto const context = getRegisterContextHash(
        ttCONFIDENTIAL_MPT_MIGRATE, account, issuanceID, ctx.tx.getSeqProxy().value());
    if (!holderKey || !lattice::verifyRegister(registerProof, context, *holderKey))
        return tecBAD_PROOF;

    auto const binding = getMigrateBinding(ctx.tx, *sleIssuance, *sleMptoken);
    if (!rs::migrate::verify({receipt.data(), receipt.size()}, {binding.data(), binding.size()}))
        return tecBAD_PROOF;

    return tesSUCCESS;
}

TER
ConfidentialMPTMigrate::doApply()
{
    auto const sleMptoken = view().peek(keylet::mptoken(ctx_.tx[sfMPTokenIssuanceID], accountID_));
    auto const encryption =
        readLatticeEncryption(ctx_.tx, {&sfHolderEncryptedAmount, &sfIssuerEncryptedAmount});
    if (!sleMptoken || !encryption)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::ConfidentialMPTMigrate::doApply : preflight decoded the encryption and "
            "preclaim read the MPToken");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // The write of a MergeInbox with a refresh, with a new key: one fresh
    // encryption of the whole balance, so the counter starts again.
    sleMptoken->at(sfHolderEncryptionKey) = ctx_.tx[sfHolderEncryptionKey];
    writeLatticeCiphertext(
        *sleMptoken, sfConfidentialBalanceSpending, lattice::partOf(*encryption, 0));
    writeLatticeCiphertext(*sleMptoken, sfIssuerEncryptedBalance, lattice::partOf(*encryption, 1));
    writeLatticeCiphertext(*sleMptoken, sfConfidentialBalanceInbox, lattice::zeroTransfer());
    sleMptoken->at(sfConfidentialAdds) = 1;
    incrementConfidentialVersion(*sleMptoken);

    // The lattice path has no auditor, no key epoch and no recovery key.
    for (auto const* field : std::initializer_list<SField const*>{
             &sfAuditorEncryptedBalance,
             &sfIssuerKeyMirrorEpoch,
             &sfAuditorKeyMirrorEpoch,
             &sfIssuerMirrorEncryptionKey,
             &sfRecoveryKey})
        sleMptoken->makeFieldAbsent(*field);

    view().update(sleMptoken);
    return tesSUCCESS;
}

void
ConfidentialMPTMigrate::visitInvariantEntry(
    bool,
    std::shared_ptr<SLE const> const&,
    std::shared_ptr<SLE const> const&)
{
}

bool
ConfidentialMPTMigrate::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
