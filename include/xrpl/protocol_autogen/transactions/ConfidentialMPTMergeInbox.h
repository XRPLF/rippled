// This file is auto-generated. Do not edit.
#pragma once

#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STParsedJSON.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol_autogen/TransactionBase.h>
#include <xrpl/protocol_autogen/TransactionBuilderBase.h>
#include <xrpl/json/json_value.h>

#include <stdexcept>
#include <optional>

namespace xrpl::transactions {

class ConfidentialMPTMergeInboxBuilder;

/**
 * @brief Transaction: ConfidentialMPTMergeInbox
 *
 * Type: ttCONFIDENTIAL_MPT_MERGE_INBOX (86)
 * Delegable: Delegation::Delegable
 * Amendment: featureConfidentialTransfer
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use ConfidentialMPTMergeInboxBuilder to construct new transactions.
 */
class ConfidentialMPTMergeInbox : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttCONFIDENTIAL_MPT_MERGE_INBOX;

    /**
     * @brief Construct a ConfidentialMPTMergeInbox transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit ConfidentialMPTMergeInbox(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for ConfidentialMPTMergeInbox");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfMPTokenIssuanceID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT192::type::value_type
    getMPTokenIssuanceID() const
    {
        return this->tx_->at(sfMPTokenIssuanceID);
    }

    /**
     * @brief Get sfHolderEncryptedAmount (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getHolderEncryptedAmount() const
    {
        if (hasHolderEncryptedAmount())
        {
            return this->tx_->at(sfHolderEncryptedAmount);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfHolderEncryptedAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasHolderEncryptedAmount() const
    {
        return this->tx_->isFieldPresent(sfHolderEncryptedAmount);
    }

    /**
     * @brief Get sfIssuerEncryptedAmount (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getIssuerEncryptedAmount() const
    {
        if (hasIssuerEncryptedAmount())
        {
            return this->tx_->at(sfIssuerEncryptedAmount);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfIssuerEncryptedAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasIssuerEncryptedAmount() const
    {
        return this->tx_->isFieldPresent(sfIssuerEncryptedAmount);
    }

    /**
     * @brief Get sfZKProof (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getZKProof() const
    {
        if (hasZKProof())
        {
            return this->tx_->at(sfZKProof);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfZKProof is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasZKProof() const
    {
        return this->tx_->isFieldPresent(sfZKProof);
    }
};

/**
 * @brief Builder for ConfidentialMPTMergeInbox transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class ConfidentialMPTMergeInboxBuilder : public TransactionBuilderBase<ConfidentialMPTMergeInboxBuilder>
{
public:
    /**
     * @brief Construct a new ConfidentialMPTMergeInboxBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param mPTokenIssuanceID The sfMPTokenIssuanceID field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    ConfidentialMPTMergeInboxBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_UINT192::type::value_type> const& mPTokenIssuanceID,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<ConfidentialMPTMergeInboxBuilder>(ttCONFIDENTIAL_MPT_MERGE_INBOX, account, sequence, fee)
    {
        setMPTokenIssuanceID(mPTokenIssuanceID);
    }

    /**
     * @brief Construct a ConfidentialMPTMergeInboxBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    ConfidentialMPTMergeInboxBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttCONFIDENTIAL_MPT_MERGE_INBOX)
        {
            throw std::runtime_error("Invalid transaction type for ConfidentialMPTMergeInboxBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfMPTokenIssuanceID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTMergeInboxBuilder&
    setMPTokenIssuanceID(std::decay_t<typename SF_UINT192::type::value_type> const& value)
    {
        object_[sfMPTokenIssuanceID] = value;
        return *this;
    }

    /**
     * @brief Set sfHolderEncryptedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTMergeInboxBuilder&
    setHolderEncryptedAmount(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfHolderEncryptedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfIssuerEncryptedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTMergeInboxBuilder&
    setIssuerEncryptedAmount(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfIssuerEncryptedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfZKProof (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTMergeInboxBuilder&
    setZKProof(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfZKProof] = value;
        return *this;
    }

    /**
     * @brief Build and return the ConfidentialMPTMergeInbox wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    ConfidentialMPTMergeInbox
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return ConfidentialMPTMergeInbox{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
