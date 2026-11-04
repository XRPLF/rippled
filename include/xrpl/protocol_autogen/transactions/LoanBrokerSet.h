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

class LoanBrokerSetBuilder;

/**
 * @brief Transaction: LoanBrokerSet
 *
 * Type: ttLOAN_BROKER_SET (74)
 * Delegable: Delegation::NotDelegable
 * Amendment: featureLendingProtocol
 * Privileges: Privilege::CreatePseudoAcct | Privilege::MayAuthorizeMpt
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use LoanBrokerSetBuilder to construct new transactions.
 */
class LoanBrokerSet : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttLOAN_BROKER_SET;

    /**
     * @brief Construct a LoanBrokerSet transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit LoanBrokerSet(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for LoanBrokerSet");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfVaultID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT256::type::value_type
    getVaultID() const
    {
        return this->tx_->at(sfVaultID);
    }

    /**
     * @brief Get sfLoanBrokerID (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT256::type::value_type>
    getLoanBrokerID() const
    {
        if (hasLoanBrokerID())
        {
            return this->tx_->at(sfLoanBrokerID);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfLoanBrokerID is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLoanBrokerID() const
    {
        return this->tx_->isFieldPresent(sfLoanBrokerID);
    }

    /**
     * @brief Get sfData (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getData() const
    {
        if (hasData())
        {
            return this->tx_->at(sfData);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfData is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasData() const
    {
        return this->tx_->isFieldPresent(sfData);
    }

    /**
     * @brief Get sfManagementFeeRate (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT16::type::value_type>
    getManagementFeeRate() const
    {
        if (hasManagementFeeRate())
        {
            return this->tx_->at(sfManagementFeeRate);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfManagementFeeRate is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasManagementFeeRate() const
    {
        return this->tx_->isFieldPresent(sfManagementFeeRate);
    }

    /**
     * @brief Get sfDebtMaximum (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getDebtMaximum() const
    {
        if (hasDebtMaximum())
        {
            return this->tx_->at(sfDebtMaximum);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfDebtMaximum is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasDebtMaximum() const
    {
        return this->tx_->isFieldPresent(sfDebtMaximum);
    }

    /**
     * @brief Get sfCoverRateMinimum (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getCoverRateMinimum() const
    {
        if (hasCoverRateMinimum())
        {
            return this->tx_->at(sfCoverRateMinimum);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfCoverRateMinimum is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasCoverRateMinimum() const
    {
        return this->tx_->isFieldPresent(sfCoverRateMinimum);
    }

    /**
     * @brief Get sfCoverRateLiquidation (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getCoverRateLiquidation() const
    {
        if (hasCoverRateLiquidation())
        {
            return this->tx_->at(sfCoverRateLiquidation);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfCoverRateLiquidation is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasCoverRateLiquidation() const
    {
        return this->tx_->isFieldPresent(sfCoverRateLiquidation);
    }

    /**
     * @brief Get sfDomainID (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT256::type::value_type>
    getDomainID() const
    {
        if (hasDomainID())
        {
            return this->tx_->at(sfDomainID);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfDomainID is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasDomainID() const
    {
        return this->tx_->isFieldPresent(sfDomainID);
    }

    /**
     * @brief Get sfCollateralAsset (SoeOptional)
     * @note This field supports MPT (Multi-Purpose Token) amounts.
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_ISSUE::type::value_type>
    getCollateralAsset() const
    {
        if (hasCollateralAsset())
        {
            return this->tx_->at(sfCollateralAsset);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfCollateralAsset is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasCollateralAsset() const
    {
        return this->tx_->isFieldPresent(sfCollateralAsset);
    }
    /**
     * @brief Get sfPriceOracles (SoeOptional)
     * @note This is an untyped field.
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    std::optional<std::reference_wrapper<STArray const>>
    getPriceOracles() const
    {
        if (this->tx_->isFieldPresent(sfPriceOracles))
            return this->tx_->getFieldArray(sfPriceOracles);
        return std::nullopt;
    }

    /**
     * @brief Check if sfPriceOracles is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasPriceOracles() const
    {
        return this->tx_->isFieldPresent(sfPriceOracles);
    }

    /**
     * @brief Get sfPriceMaxAge (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getPriceMaxAge() const
    {
        if (hasPriceMaxAge())
        {
            return this->tx_->at(sfPriceMaxAge);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfPriceMaxAge is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasPriceMaxAge() const
    {
        return this->tx_->isFieldPresent(sfPriceMaxAge);
    }

    /**
     * @brief Get sfLTVInitial (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getLTVInitial() const
    {
        if (hasLTVInitial())
        {
            return this->tx_->at(sfLTVInitial);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfLTVInitial is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLTVInitial() const
    {
        return this->tx_->isFieldPresent(sfLTVInitial);
    }

    /**
     * @brief Get sfLTVMaintenance (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getLTVMaintenance() const
    {
        if (hasLTVMaintenance())
        {
            return this->tx_->at(sfLTVMaintenance);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfLTVMaintenance is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLTVMaintenance() const
    {
        return this->tx_->isFieldPresent(sfLTVMaintenance);
    }

    /**
     * @brief Get sfLTVLiquidation (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getLTVLiquidation() const
    {
        if (hasLTVLiquidation())
        {
            return this->tx_->at(sfLTVLiquidation);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfLTVLiquidation is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLTVLiquidation() const
    {
        return this->tx_->isFieldPresent(sfLTVLiquidation);
    }

    /**
     * @brief Get sfMarginCallPeriod (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getMarginCallPeriod() const
    {
        if (hasMarginCallPeriod())
        {
            return this->tx_->at(sfMarginCallPeriod);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfMarginCallPeriod is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasMarginCallPeriod() const
    {
        return this->tx_->isFieldPresent(sfMarginCallPeriod);
    }

    /**
     * @brief Get sfLiquidationBonus (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getLiquidationBonus() const
    {
        if (hasLiquidationBonus())
        {
            return this->tx_->at(sfLiquidationBonus);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfLiquidationBonus is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLiquidationBonus() const
    {
        return this->tx_->isFieldPresent(sfLiquidationBonus);
    }
};

/**
 * @brief Builder for LoanBrokerSet transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class LoanBrokerSetBuilder : public TransactionBuilderBase<LoanBrokerSetBuilder>
{
public:
    /**
     * @brief Construct a new LoanBrokerSetBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param vaultID The sfVaultID field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    LoanBrokerSetBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_UINT256::type::value_type> const& vaultID,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<LoanBrokerSetBuilder>(ttLOAN_BROKER_SET, account, sequence, fee)
    {
        setVaultID(vaultID);
    }

    /**
     * @brief Construct a LoanBrokerSetBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    LoanBrokerSetBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttLOAN_BROKER_SET)
        {
            throw std::runtime_error("Invalid transaction type for LoanBrokerSetBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfVaultID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setVaultID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfVaultID] = value;
        return *this;
    }

    /**
     * @brief Set sfLoanBrokerID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setLoanBrokerID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfLoanBrokerID] = value;
        return *this;
    }

    /**
     * @brief Set sfData (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setData(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfData] = value;
        return *this;
    }

    /**
     * @brief Set sfManagementFeeRate (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setManagementFeeRate(std::decay_t<typename SF_UINT16::type::value_type> const& value)
    {
        object_[sfManagementFeeRate] = value;
        return *this;
    }

    /**
     * @brief Set sfDebtMaximum (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setDebtMaximum(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfDebtMaximum] = value;
        return *this;
    }

    /**
     * @brief Set sfCoverRateMinimum (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setCoverRateMinimum(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfCoverRateMinimum] = value;
        return *this;
    }

    /**
     * @brief Set sfCoverRateLiquidation (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setCoverRateLiquidation(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfCoverRateLiquidation] = value;
        return *this;
    }

    /**
     * @brief Set sfDomainID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setDomainID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfDomainID] = value;
        return *this;
    }

    /**
     * @brief Set sfCollateralAsset (SoeOptional)
     * @note This field supports MPT (Multi-Purpose Token) amounts.
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setCollateralAsset(std::decay_t<typename SF_ISSUE::type::value_type> const& value)
    {
        object_[sfCollateralAsset] = STIssue(sfCollateralAsset, value);
        return *this;
    }

    /**
     * @brief Set sfPriceOracles (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setPriceOracles(STArray const& value)
    {
        object_.setFieldArray(sfPriceOracles, value);
        return *this;
    }

    /**
     * @brief Set sfPriceMaxAge (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setPriceMaxAge(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPriceMaxAge] = value;
        return *this;
    }

    /**
     * @brief Set sfLTVInitial (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setLTVInitial(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfLTVInitial] = value;
        return *this;
    }

    /**
     * @brief Set sfLTVMaintenance (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setLTVMaintenance(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfLTVMaintenance] = value;
        return *this;
    }

    /**
     * @brief Set sfLTVLiquidation (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setLTVLiquidation(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfLTVLiquidation] = value;
        return *this;
    }

    /**
     * @brief Set sfMarginCallPeriod (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setMarginCallPeriod(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfMarginCallPeriod] = value;
        return *this;
    }

    /**
     * @brief Set sfLiquidationBonus (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    LoanBrokerSetBuilder&
    setLiquidationBonus(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfLiquidationBonus] = value;
        return *this;
    }

    /**
     * @brief Build and return the LoanBrokerSet wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    LoanBrokerSet
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return LoanBrokerSet{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
