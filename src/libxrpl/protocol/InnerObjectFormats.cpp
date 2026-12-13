#include <xrpl/protocol/InnerObjectFormats.h>

#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SOTemplate.h>

namespace xrpl {

InnerObjectFormats::InnerObjectFormats()
{
    // inner objects with the default fields have to be
    // constructed with STObject::makeInnerObject()

    add(sfSignerEntry.jsonName,
        sfSignerEntry.getCode(),
        {
            {sfAccount, SoeRequired},
            {sfSignerWeight, SoeRequired},
            {sfWalletLocator, SoeOptional},
        });

    add(sfSigner.jsonName,
        sfSigner.getCode(),
        {
            {sfAccount, SoeRequired},
            {sfSigningPubKey, SoeRequired},
            {sfTxnSignature, SoeRequired},
        });

    add(sfMajority.jsonName,
        sfMajority.getCode(),
        {
            {sfAmendment, SoeRequired},
            {sfCloseTime, SoeRequired},
        });

    add(sfDisabledValidator.jsonName,
        sfDisabledValidator.getCode(),
        {
            {sfPublicKey, SoeRequired},
            {sfFirstLedgerSequence, SoeRequired},
        });

    add(sfNFToken.jsonName,
        sfNFToken.getCode(),
        {
            {sfNFTokenID, SoeRequired},
            {sfURI, SoeOptional},
        });

    add(sfVoteEntry.jsonName,
        sfVoteEntry.getCode(),
        {
            {sfAccount, SoeRequired},
            {sfTradingFee, SoeDefault},
            {sfVoteWeight, SoeRequired},
            {sfAmplification, SoeOptional},
        });

    add(sfAuctionSlot.jsonName,
        sfAuctionSlot.getCode(),
        {
            {sfAccount, SoeRequired},
            {sfExpiration, SoeRequired},
            {sfDiscountedFee, SoeDefault},
            {sfPrice, SoeRequired},
            {sfAuthAccounts, SoeOptional},
        });

    for (SField const* field : {&sfFirewallLimit, &sfLowFirewallLimit, &sfHighFirewallLimit})
    {
        add(field->jsonName,
            field->getCode(),
            {
                {sfLimitAmount, SoeRequired},
                {sfPeriod, SoeRequired},
                {sfSpent, SoeRequired},
                {sfStartDate, SoeRequired},
            });
    }

    add(sfAuthAccount.jsonName,
        sfAuthAccount.getCode(),
        {
            {sfAccount, SoeRequired},
        });

    add(sfPriceData.jsonName,
        sfPriceData.getCode(),
        {
            {sfBaseAsset, SoeRequired},
            {sfQuoteAsset, SoeRequired},
            {sfAssetPrice, SoeOptional},
            {sfScale, SoeDefault},
        });

    add(sfPriceOracle.jsonName,
        sfPriceOracle.getCode(),
        {
            {sfOwner, SoeRequired},
            {sfOracleDocumentID, SoeRequired},
        });

    add(sfMandateEntry.jsonName,
        sfMandateEntry.getCode(),
        {
            {sfAsset, SoeRequired, SoeMptSupported},
            {sfPositionMaximum, SoeDefault},
            {sfDomainID, SoeOptional},
            {sfMarkSource, SoeDefault},
        });

    add(sfPendingUpdate.jsonName,
        sfPendingUpdate.getCode(),
        {
            {sfManager, SoeOptional},
            {sfValuer, SoeOptional},
            {sfGuardian, SoeOptional},
            {sfMandate, SoeOptional},
            {sfDeployedMaximum, SoeOptional},
            {sfCoverRateMinimum, SoeOptional},
            {sfCoverRateLiquidation, SoeOptional},
            {sfManagementFeeRate, SoeOptional},
            {sfPerformanceFeeRate, SoeOptional},
            {sfMarkMoveLimit, SoeOptional},
            {sfMarkHaltPeriod, SoeOptional},
            {sfMarkStaleAfter, SoeOptional},
            {sfTimelock, SoeOptional},
        });

    add(sfCredential.jsonName,
        sfCredential.getCode(),
        {
            {sfIssuer, SoeRequired},
            {sfCredentialType, SoeRequired},
        });

    add(sfPermission.jsonName, sfPermission.getCode(), {{sfPermissionValue, SoeRequired}});

    add(sfBatchSigner.jsonName,
        sfBatchSigner.getCode(),
        {
            {sfAccount, SoeRequired},
            {sfSigningPubKey, SoeOptional},
            {sfTxnSignature, SoeOptional},
            {sfSigners, SoeOptional},
        });

    add(sfBook.jsonName,
        sfBook.getCode(),
        {
            {sfBookDirectory, SoeRequired},
            {sfBookNode, SoeRequired},
        });

    add(sfPasskey.jsonName,
        sfPasskey.getCode(),
        {
            {sfPasskeyID, SoeRequired},
            {sfPublicKey, SoeRequired},
        });

    add(sfPasskeySignature.jsonName,
        sfPasskeySignature.getCode(),
        {
            {sfPasskeyID, SoeRequired},
            {sfAuthenticatorData, SoeRequired},
            {sfClientDataJSON, SoeRequired},
            {sfSignature, SoeRequired},
        });

    add(sfCounterpartySignature.jsonName,
        sfCounterpartySignature.getCode(),
        {
            {sfSigningPubKey, SoeOptional},
            {sfTxnSignature, SoeOptional},
            {sfSigners, SoeOptional},
        });

    add(sfTranche.jsonName,
        sfTranche.getCode(),
        {
            {sfShareMPTID, SoeOptional},
            {sfInterestRate, SoeRequired},
            {sfSubordinationMinimum, SoeDefault},
            {sfPrincipalOutstanding, SoeDefault},
            {sfInterestAccrued, SoeDefault},
            {sfMPTokenMetadata, SoeOptional},
        });

    add(sfSponsorSignature.jsonName,
        sfSponsorSignature.getCode(),
        {
            {sfSigningPubKey, SoeOptional},
            {sfTxnSignature, SoeOptional},
            {sfSigners, SoeOptional},
        });

    // One entry in a confidential ballot ciphertext vector: an ElGamal
    // ciphertext, plus (on cast transactions) the matching Pedersen
    // commitment used for the aggregated range proof.
    add(sfBallotOption.jsonName,
        sfBallotOption.getCode(),
        {
            {sfEncryptedVote, SoeRequired},
            {sfAmountCommitment, SoeOptional},
            {sfZKProof, SoeOptional},
        });

    // One entry in a finalized ballot's plaintext result vector.
    add(sfBallotResult.jsonName,
        sfBallotResult.getCode(),
        {
            {sfBallotWeight, SoeRequired},
        });

    add(sfIndexOracle.jsonName,
        sfIndexOracle.getCode(),
        {
            {sfOwner, SoeRequired},
            {sfOracleDocumentID, SoeRequired},
        });

    add(sfMarginTier.jsonName,
        sfMarginTier.getCode(),
        {
            {sfNotionalMax, SoeRequired},
            {sfInitialMarginRate, SoeRequired},
            {sfMaintenanceMarginRate, SoeRequired},
        });

    add(sfFunction.jsonName,
        sfFunction.getCode(),
        {
            {sfFunctionName, SoeRequired},
            {sfParameters, SoeOptional},
        });

    add(sfInstanceParameter.jsonName,
        sfInstanceParameter.getCode(),
        {
            {sfParameterFlag, SoeRequired},
            {sfParameterType, SoeRequired},
        });

    add(sfInstanceParameterValue.jsonName,
        sfInstanceParameterValue.getCode(),
        {
            {sfParameterFlag, SoeRequired},
            {sfParameterValue, SoeRequired},
        });

    add(sfParameter.jsonName,
        sfParameter.getCode(),
        {
            {sfParameterFlag, SoeOptional},
            {sfParameterType, SoeOptional},
            {sfParameterValue, SoeOptional},
        });

    add(sfContractEvent.jsonName,
        sfContractEvent.getCode(),
        {
            {sfEventName, SoeRequired},
            {sfContractJson, SoeRequired},
        });
}

InnerObjectFormats const&
InnerObjectFormats::getInstance()
{
    static InnerObjectFormats const kInstance;
    return kInstance;
}

SOTemplate const*
InnerObjectFormats::findSOTemplateBySField(SField const& sField) const
{
    auto itemPtr = findByType(sField.getCode());
    if (itemPtr != nullptr)
        return &itemPtr->getSOTemplate();

    return nullptr;
}

}  // namespace xrpl
