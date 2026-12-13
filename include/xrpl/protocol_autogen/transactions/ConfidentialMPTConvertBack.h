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

class ConfidentialMPTConvertBackBuilder;

/**
 * @brief Transaction: ConfidentialMPTConvertBack
 *
 * Type: ttCONFIDENTIAL_MPT_CONVERT_BACK (87)
 * Delegable: Delegation::Delegable
 * Amendment: featureConfidentialTransfer
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use ConfidentialMPTConvertBackBuilder to construct new transactions.
 */
class ConfidentialMPTConvertBack : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttCONFIDENTIAL_MPT_CONVERT_BACK;

    /**
     * @brief Construct a ConfidentialMPTConvertBack transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit ConfidentialMPTConvertBack(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for ConfidentialMPTConvertBack");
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
     * @brief Get sfMPTAmount (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT64::type::value_type
    getMPTAmount() const
    {
        return this->tx_->at(sfMPTAmount);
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
     * @brief Get sfAuditorEncryptedAmount (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getAuditorEncryptedAmount() const
    {
        if (hasAuditorEncryptedAmount())
        {
            return this->tx_->at(sfAuditorEncryptedAmount);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfAuditorEncryptedAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAuditorEncryptedAmount() const
    {
        return this->tx_->isFieldPresent(sfAuditorEncryptedAmount);
    }

    /**
     * @brief Get sfBlindingFactor (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT256::type::value_type>
    getBlindingFactor() const
    {
        if (hasBlindingFactor())
        {
            return this->tx_->at(sfBlindingFactor);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfBlindingFactor is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasBlindingFactor() const
    {
        return this->tx_->isFieldPresent(sfBlindingFactor);
    }

    /**
     * @brief Get sfZKProof (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_VL::type::value_type
    getZKProof() const
    {
        return this->tx_->at(sfZKProof);
    }

    /**
     * @brief Get sfBalanceCommitment (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getBalanceCommitment() const
    {
        if (hasBalanceCommitment())
        {
            return this->tx_->at(sfBalanceCommitment);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfBalanceCommitment is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasBalanceCommitment() const
    {
        return this->tx_->isFieldPresent(sfBalanceCommitment);
    }
};

/**
 * @brief Builder for ConfidentialMPTConvertBack transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class ConfidentialMPTConvertBackBuilder : public TransactionBuilderBase<ConfidentialMPTConvertBackBuilder>
{
public:
    /**
     * @brief Construct a new ConfidentialMPTConvertBackBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param mPTokenIssuanceID The sfMPTokenIssuanceID field value.
     * @param mPTAmount The sfMPTAmount field value.
     * @param zKProof The sfZKProof field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    ConfidentialMPTConvertBackBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_UINT192::type::value_type> const& mPTokenIssuanceID,                     std::decay_t<typename SF_UINT64::type::value_type> const& mPTAmount,                     std::decay_t<typename SF_VL::type::value_type> const& zKProof,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<ConfidentialMPTConvertBackBuilder>(ttCONFIDENTIAL_MPT_CONVERT_BACK, account, sequence, fee)
    {
        setMPTokenIssuanceID(mPTokenIssuanceID);
        setMPTAmount(mPTAmount);
        setZKProof(zKProof);
    }

    /**
     * @brief Construct a ConfidentialMPTConvertBackBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    ConfidentialMPTConvertBackBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttCONFIDENTIAL_MPT_CONVERT_BACK)
        {
            throw std::runtime_error("Invalid transaction type for ConfidentialMPTConvertBackBuilder");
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
    ConfidentialMPTConvertBackBuilder&
    setMPTokenIssuanceID(std::decay_t<typename SF_UINT192::type::value_type> const& value)
    {
        object_[sfMPTokenIssuanceID] = value;
        return *this;
    }

    /**
     * @brief Set sfMPTAmount (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setMPTAmount(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfMPTAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfHolderEncryptedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setHolderEncryptedAmount(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfHolderEncryptedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfIssuerEncryptedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setIssuerEncryptedAmount(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfIssuerEncryptedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfAuditorEncryptedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setAuditorEncryptedAmount(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfAuditorEncryptedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfBlindingFactor (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setBlindingFactor(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfBlindingFactor] = value;
        return *this;
    }

    /**
     * @brief Set sfZKProof (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setZKProof(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfZKProof] = value;
        return *this;
    }

    /**
     * @brief Set sfBalanceCommitment (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ConfidentialMPTConvertBackBuilder&
    setBalanceCommitment(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfBalanceCommitment] = value;
        return *this;
    }

    /**
     * @brief Build and return the ConfidentialMPTConvertBack wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    ConfidentialMPTConvertBack
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return ConfidentialMPTConvertBack{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
