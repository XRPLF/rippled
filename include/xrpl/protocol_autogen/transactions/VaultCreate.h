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

class VaultCreateBuilder;

/**
 * @brief Transaction: VaultCreate
 *
 * Type: ttVAULT_CREATE (65)
 * Delegable: Delegation::NotDelegable
 * Amendment: featureSingleAssetVault
 * Privileges: Privilege::CreatePseudoAcct | Privilege::CreateMptIssuance | Privilege::MustModifyVault
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use VaultCreateBuilder to construct new transactions.
 */
class VaultCreate : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttVAULT_CREATE;

    /**
     * @brief Construct a VaultCreate transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit VaultCreate(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for VaultCreate");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfAsset (SoeRequired)
     * @note This field supports MPT (Multi-Purpose Token) amounts.
     * @return The field value.
     */
    [[nodiscard]]
    SF_ISSUE::type::value_type
    getAsset() const
    {
        return this->tx_->at(sfAsset);
    }

    /**
     * @brief Get sfAssetsMaximum (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAssetsMaximum() const
    {
        if (hasAssetsMaximum())
        {
            return this->tx_->at(sfAssetsMaximum);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfAssetsMaximum is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAssetsMaximum() const
    {
        return this->tx_->isFieldPresent(sfAssetsMaximum);
    }

    /**
     * @brief Get sfMPTokenMetadata (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getMPTokenMetadata() const
    {
        if (hasMPTokenMetadata())
        {
            return this->tx_->at(sfMPTokenMetadata);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfMPTokenMetadata is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasMPTokenMetadata() const
    {
        return this->tx_->isFieldPresent(sfMPTokenMetadata);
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
     * @brief Get sfWithdrawalPolicy (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getWithdrawalPolicy() const
    {
        if (hasWithdrawalPolicy())
        {
            return this->tx_->at(sfWithdrawalPolicy);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfWithdrawalPolicy is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasWithdrawalPolicy() const
    {
        return this->tx_->isFieldPresent(sfWithdrawalPolicy);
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
     * @brief Get sfScale (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getScale() const
    {
        if (hasScale())
        {
            return this->tx_->at(sfScale);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfScale is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasScale() const
    {
        return this->tx_->isFieldPresent(sfScale);
    }

    /**
     * @brief Get sfVaultKind (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getVaultKind() const
    {
        if (hasVaultKind())
        {
            return this->tx_->at(sfVaultKind);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfVaultKind is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasVaultKind() const
    {
        return this->tx_->isFieldPresent(sfVaultKind);
    }

    /**
     * @brief Get sfSubscriptionDate (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getSubscriptionDate() const
    {
        if (hasSubscriptionDate())
        {
            return this->tx_->at(sfSubscriptionDate);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfSubscriptionDate is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasSubscriptionDate() const
    {
        return this->tx_->isFieldPresent(sfSubscriptionDate);
    }

    /**
     * @brief Get sfRedemptionDate (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getRedemptionDate() const
    {
        if (hasRedemptionDate())
        {
            return this->tx_->at(sfRedemptionDate);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfRedemptionDate is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasRedemptionDate() const
    {
        return this->tx_->isFieldPresent(sfRedemptionDate);
    }

    /**
     * @brief Get sfDealingInterval (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getDealingInterval() const
    {
        if (hasDealingInterval())
        {
            return this->tx_->at(sfDealingInterval);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfDealingInterval is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasDealingInterval() const
    {
        return this->tx_->isFieldPresent(sfDealingInterval);
    }

    /**
     * @brief Get sfDealingWindow (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getDealingWindow() const
    {
        if (hasDealingWindow())
        {
            return this->tx_->at(sfDealingWindow);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfDealingWindow is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasDealingWindow() const
    {
        return this->tx_->isFieldPresent(sfDealingWindow);
    }

    /**
     * @brief Get sfDepositFee (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getDepositFee() const
    {
        if (hasDepositFee())
        {
            return this->tx_->at(sfDepositFee);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfDepositFee is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasDepositFee() const
    {
        return this->tx_->isFieldPresent(sfDepositFee);
    }

    /**
     * @brief Get sfRedemptionFee (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getRedemptionFee() const
    {
        if (hasRedemptionFee())
        {
            return this->tx_->at(sfRedemptionFee);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfRedemptionFee is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasRedemptionFee() const
    {
        return this->tx_->isFieldPresent(sfRedemptionFee);
    }

    /**
     * @brief Get sfRedemptionPeriod (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getRedemptionPeriod() const
    {
        if (hasRedemptionPeriod())
        {
            return this->tx_->at(sfRedemptionPeriod);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfRedemptionPeriod is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasRedemptionPeriod() const
    {
        return this->tx_->isFieldPresent(sfRedemptionPeriod);
    }

    /**
     * @brief Get sfAccountingMethod (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getAccountingMethod() const
    {
        if (hasAccountingMethod())
        {
            return this->tx_->at(sfAccountingMethod);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfAccountingMethod is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAccountingMethod() const
    {
        return this->tx_->isFieldPresent(sfAccountingMethod);
    }
    /**
     * @brief Get sfTranches (SoeOptional)
     * @note This is an untyped field.
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    std::optional<std::reference_wrapper<STArray const>>
    getTranches() const
    {
        if (this->tx_->isFieldPresent(sfTranches))
            return this->tx_->getFieldArray(sfTranches);
        return std::nullopt;
    }

    /**
     * @brief Check if sfTranches is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasTranches() const
    {
        return this->tx_->isFieldPresent(sfTranches);
    }
};

/**
 * @brief Builder for VaultCreate transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class VaultCreateBuilder : public TransactionBuilderBase<VaultCreateBuilder>
{
public:
    /**
     * @brief Construct a new VaultCreateBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param asset The sfAsset field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    VaultCreateBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_ISSUE::type::value_type> const& asset,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<VaultCreateBuilder>(ttVAULT_CREATE, account, sequence, fee)
    {
        setAsset(asset);
    }

    /**
     * @brief Construct a VaultCreateBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    VaultCreateBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttVAULT_CREATE)
        {
            throw std::runtime_error("Invalid transaction type for VaultCreateBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfAsset (SoeRequired)
     * @note This field supports MPT (Multi-Purpose Token) amounts.
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setAsset(std::decay_t<typename SF_ISSUE::type::value_type> const& value)
    {
        object_[sfAsset] = STIssue(sfAsset, value);
        return *this;
    }

    /**
     * @brief Set sfAssetsMaximum (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setAssetsMaximum(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAssetsMaximum] = value;
        return *this;
    }

    /**
     * @brief Set sfMPTokenMetadata (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setMPTokenMetadata(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfMPTokenMetadata] = value;
        return *this;
    }

    /**
     * @brief Set sfDomainID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setDomainID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfDomainID] = value;
        return *this;
    }

    /**
     * @brief Set sfWithdrawalPolicy (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setWithdrawalPolicy(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfWithdrawalPolicy] = value;
        return *this;
    }

    /**
     * @brief Set sfData (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setData(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfData] = value;
        return *this;
    }

    /**
     * @brief Set sfScale (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setScale(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfScale] = value;
        return *this;
    }

    /**
     * @brief Set sfVaultKind (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setVaultKind(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfVaultKind] = value;
        return *this;
    }

    /**
     * @brief Set sfSubscriptionDate (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setSubscriptionDate(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfSubscriptionDate] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionDate (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setRedemptionDate(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionDate] = value;
        return *this;
    }

    /**
     * @brief Set sfDealingInterval (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setDealingInterval(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfDealingInterval] = value;
        return *this;
    }

    /**
     * @brief Set sfDealingWindow (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setDealingWindow(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfDealingWindow] = value;
        return *this;
    }

    /**
     * @brief Set sfDepositFee (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setDepositFee(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfDepositFee] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionFee (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setRedemptionFee(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionFee] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionPeriod (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setRedemptionPeriod(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionPeriod] = value;
        return *this;
    }

    /**
     * @brief Set sfAccountingMethod (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setAccountingMethod(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfAccountingMethod] = value;
        return *this;
    }

    /**
     * @brief Set sfTranches (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultCreateBuilder&
    setTranches(STArray const& value)
    {
        object_.setFieldArray(sfTranches, value);
        return *this;
    }

    /**
     * @brief Build and return the VaultCreate wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    VaultCreate
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return VaultCreate{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
