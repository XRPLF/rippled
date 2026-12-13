// This file is auto-generated. Do not edit.
#pragma once

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STParsedJSON.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol_autogen/LedgerEntryBase.h>
#include <xrpl/protocol_autogen/LedgerEntryBuilderBase.h>
#include <xrpl/json/json_value.h>

#include <stdexcept>
#include <optional>

namespace xrpl::ledger_entries {

class VaultBuilder;

/**
 * @brief Ledger Entry: Vault
 *
 * Type: ltVAULT (0x0084)
 * RPC Name: vault
 *
 * Immutable wrapper around SLE providing type-safe field access.
 * Use VaultBuilder to construct new ledger entries.
 */
class Vault : public LedgerEntryBase
{
public:
    static constexpr LedgerEntryType entryType = ltVAULT;

    /**
     * @brief Construct a Vault ledger entry wrapper from an existing SLE object.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    explicit Vault(SLE::const_pointer sle)
        : LedgerEntryBase(std::move(sle))
    {
        // Verify ledger entry type
        if (sle_->getType() != entryType)
        {
            throw std::runtime_error("Invalid ledger entry type for Vault");
        }
    }

    // Ledger entry-specific field getters

    /**
     * @brief Get sfPreviousTxnID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT256::type::value_type
    getPreviousTxnID() const
    {
        return this->sle_->at(sfPreviousTxnID);
    }

    /**
     * @brief Get sfPreviousTxnLgrSeq (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT32::type::value_type
    getPreviousTxnLgrSeq() const
    {
        return this->sle_->at(sfPreviousTxnLgrSeq);
    }

    /**
     * @brief Get sfSequence (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT32::type::value_type
    getSequence() const
    {
        return this->sle_->at(sfSequence);
    }

    /**
     * @brief Get sfOwnerNode (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT64::type::value_type
    getOwnerNode() const
    {
        return this->sle_->at(sfOwnerNode);
    }

    /**
     * @brief Get sfOwner (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_ACCOUNT::type::value_type
    getOwner() const
    {
        return this->sle_->at(sfOwner);
    }

    /**
     * @brief Get sfAccount (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_ACCOUNT::type::value_type
    getAccount() const
    {
        return this->sle_->at(sfAccount);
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
            return this->sle_->at(sfData);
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
        return this->sle_->isFieldPresent(sfData);
    }

    /**
     * @brief Get sfAsset (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_ISSUE::type::value_type
    getAsset() const
    {
        return this->sle_->at(sfAsset);
    }

    /**
     * @brief Get sfAssetsTotal (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAssetsTotal() const
    {
        if (hasAssetsTotal())
            return this->sle_->at(sfAssetsTotal);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAssetsTotal is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAssetsTotal() const
    {
        return this->sle_->isFieldPresent(sfAssetsTotal);
    }

    /**
     * @brief Get sfAssetsAvailable (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAssetsAvailable() const
    {
        if (hasAssetsAvailable())
            return this->sle_->at(sfAssetsAvailable);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAssetsAvailable is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAssetsAvailable() const
    {
        return this->sle_->isFieldPresent(sfAssetsAvailable);
    }

    /**
     * @brief Get sfAssetsMaximum (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAssetsMaximum() const
    {
        if (hasAssetsMaximum())
            return this->sle_->at(sfAssetsMaximum);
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
        return this->sle_->isFieldPresent(sfAssetsMaximum);
    }

    /**
     * @brief Get sfLossUnrealized (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getLossUnrealized() const
    {
        if (hasLossUnrealized())
            return this->sle_->at(sfLossUnrealized);
        return std::nullopt;
    }

    /**
     * @brief Check if sfLossUnrealized is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLossUnrealized() const
    {
        return this->sle_->isFieldPresent(sfLossUnrealized);
    }

    /**
     * @brief Get sfYieldUnrealized (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getYieldUnrealized() const
    {
        if (hasYieldUnrealized())
            return this->sle_->at(sfYieldUnrealized);
        return std::nullopt;
    }

    /**
     * @brief Check if sfYieldUnrealized is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasYieldUnrealized() const
    {
        return this->sle_->isFieldPresent(sfYieldUnrealized);
    }

    /**
     * @brief Get sfAssetsDeployed (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAssetsDeployed() const
    {
        if (hasAssetsDeployed())
            return this->sle_->at(sfAssetsDeployed);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAssetsDeployed is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAssetsDeployed() const
    {
        return this->sle_->isFieldPresent(sfAssetsDeployed);
    }

    /**
     * @brief Get sfUnearnedInterest (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getUnearnedInterest() const
    {
        if (hasUnearnedInterest())
            return this->sle_->at(sfUnearnedInterest);
        return std::nullopt;
    }

    /**
     * @brief Check if sfUnearnedInterest is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasUnearnedInterest() const
    {
        return this->sle_->isFieldPresent(sfUnearnedInterest);
    }

    /**
     * @brief Get sfAccrualRate (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAccrualRate() const
    {
        if (hasAccrualRate())
            return this->sle_->at(sfAccrualRate);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAccrualRate is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAccrualRate() const
    {
        return this->sle_->isFieldPresent(sfAccrualRate);
    }

    /**
     * @brief Get sfAccrualAnchor (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getAccrualAnchor() const
    {
        if (hasAccrualAnchor())
            return this->sle_->at(sfAccrualAnchor);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAccrualAnchor is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAccrualAnchor() const
    {
        return this->sle_->isFieldPresent(sfAccrualAnchor);
    }

    /**
     * @brief Get sfShareMPTID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT192::type::value_type
    getShareMPTID() const
    {
        return this->sle_->at(sfShareMPTID);
    }

    /**
     * @brief Get sfWithdrawalPolicy (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT8::type::value_type
    getWithdrawalPolicy() const
    {
        return this->sle_->at(sfWithdrawalPolicy);
    }

    /**
     * @brief Get sfAccountingMethod (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getAccountingMethod() const
    {
        if (hasAccountingMethod())
            return this->sle_->at(sfAccountingMethod);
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
        return this->sle_->isFieldPresent(sfAccountingMethod);
    }

    /**
     * @brief Get sfScale (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getScale() const
    {
        if (hasScale())
            return this->sle_->at(sfScale);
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
        return this->sle_->isFieldPresent(sfScale);
    }

    /**
     * @brief Get sfLEVersion (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getLEVersion() const
    {
        if (hasLEVersion())
            return this->sle_->at(sfLEVersion);
        return std::nullopt;
    }

    /**
     * @brief Check if sfLEVersion is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLEVersion() const
    {
        return this->sle_->isFieldPresent(sfLEVersion);
    }

    /**
     * @brief Get sfVaultKind (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getVaultKind() const
    {
        if (hasVaultKind())
            return this->sle_->at(sfVaultKind);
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
        return this->sle_->isFieldPresent(sfVaultKind);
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
            return this->sle_->at(sfSubscriptionDate);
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
        return this->sle_->isFieldPresent(sfSubscriptionDate);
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
            return this->sle_->at(sfRedemptionDate);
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
        return this->sle_->isFieldPresent(sfRedemptionDate);
    }

    /**
     * @brief Get sfDealingInterval (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getDealingInterval() const
    {
        if (hasDealingInterval())
            return this->sle_->at(sfDealingInterval);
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
        return this->sle_->isFieldPresent(sfDealingInterval);
    }

    /**
     * @brief Get sfDealingWindow (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getDealingWindow() const
    {
        if (hasDealingWindow())
            return this->sle_->at(sfDealingWindow);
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
        return this->sle_->isFieldPresent(sfDealingWindow);
    }

    /**
     * @brief Get sfStruckPrice (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getStruckPrice() const
    {
        if (hasStruckPrice())
            return this->sle_->at(sfStruckPrice);
        return std::nullopt;
    }

    /**
     * @brief Check if sfStruckPrice is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasStruckPrice() const
    {
        return this->sle_->isFieldPresent(sfStruckPrice);
    }

    /**
     * @brief Get sfStruckDepositPrice (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_NUMBER::type::value_type>
    getStruckDepositPrice() const
    {
        if (hasStruckDepositPrice())
            return this->sle_->at(sfStruckDepositPrice);
        return std::nullopt;
    }

    /**
     * @brief Check if sfStruckDepositPrice is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasStruckDepositPrice() const
    {
        return this->sle_->isFieldPresent(sfStruckDepositPrice);
    }

    /**
     * @brief Get sfStruckUntil (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getStruckUntil() const
    {
        if (hasStruckUntil())
            return this->sle_->at(sfStruckUntil);
        return std::nullopt;
    }

    /**
     * @brief Check if sfStruckUntil is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasStruckUntil() const
    {
        return this->sle_->isFieldPresent(sfStruckUntil);
    }

    /**
     * @brief Get sfDepositFee (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getDepositFee() const
    {
        if (hasDepositFee())
            return this->sle_->at(sfDepositFee);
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
        return this->sle_->isFieldPresent(sfDepositFee);
    }

    /**
     * @brief Get sfRedemptionFee (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getRedemptionFee() const
    {
        if (hasRedemptionFee())
            return this->sle_->at(sfRedemptionFee);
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
        return this->sle_->isFieldPresent(sfRedemptionFee);
    }

    /**
     * @brief Get sfRedemptionPeriod (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getRedemptionPeriod() const
    {
        if (hasRedemptionPeriod())
            return this->sle_->at(sfRedemptionPeriod);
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
        return this->sle_->isFieldPresent(sfRedemptionPeriod);
    }

    /**
     * @brief Get sfTranches (SoeOptional)
     * @note This is an untyped field (unknown).
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    std::optional<std::reference_wrapper<STArray const>>
    getTranches() const
    {
        if (this->sle_->isFieldPresent(sfTranches))
            return this->sle_->getFieldArray(sfTranches);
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
        return this->sle_->isFieldPresent(sfTranches);
    }

    /**
     * @brief Get sfTrancheAccrualTime (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getTrancheAccrualTime() const
    {
        if (hasTrancheAccrualTime())
            return this->sle_->at(sfTrancheAccrualTime);
        return std::nullopt;
    }

    /**
     * @brief Check if sfTrancheAccrualTime is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasTrancheAccrualTime() const
    {
        return this->sle_->isFieldPresent(sfTrancheAccrualTime);
    }

    /**
     * @brief Get sfManagedPositionCount (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getManagedPositionCount() const
    {
        if (hasManagedPositionCount())
            return this->sle_->at(sfManagedPositionCount);
        return std::nullopt;
    }

    /**
     * @brief Check if sfManagedPositionCount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasManagedPositionCount() const
    {
        return this->sle_->isFieldPresent(sfManagedPositionCount);
    }

    /**
     * @brief Get sfMarkHaltUntil (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getMarkHaltUntil() const
    {
        if (hasMarkHaltUntil())
            return this->sle_->at(sfMarkHaltUntil);
        return std::nullopt;
    }

    /**
     * @brief Check if sfMarkHaltUntil is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasMarkHaltUntil() const
    {
        return this->sle_->isFieldPresent(sfMarkHaltUntil);
    }
};

/**
 * @brief Builder for Vault ledger entries.
 *
 * Provides a fluent interface for constructing ledger entries with method chaining.
 * Uses STObject internally for flexible ledger entry construction.
 * Inherits common field setters from LedgerEntryBuilderBase.
 */
class VaultBuilder : public LedgerEntryBuilderBase<VaultBuilder>
{
public:
    /**
     * @brief Construct a new VaultBuilder with required fields.
     * @param previousTxnID The sfPreviousTxnID field value.
     * @param previousTxnLgrSeq The sfPreviousTxnLgrSeq field value.
     * @param sequence The sfSequence field value.
     * @param ownerNode The sfOwnerNode field value.
     * @param owner The sfOwner field value.
     * @param account The sfAccount field value.
     * @param asset The sfAsset field value.
     * @param shareMPTID The sfShareMPTID field value.
     * @param withdrawalPolicy The sfWithdrawalPolicy field value.
     */
    VaultBuilder(std::decay_t<typename SF_UINT256::type::value_type> const& previousTxnID,std::decay_t<typename SF_UINT32::type::value_type> const& previousTxnLgrSeq,std::decay_t<typename SF_UINT32::type::value_type> const& sequence,std::decay_t<typename SF_UINT64::type::value_type> const& ownerNode,std::decay_t<typename SF_ACCOUNT::type::value_type> const& owner,std::decay_t<typename SF_ACCOUNT::type::value_type> const& account,std::decay_t<typename SF_ISSUE::type::value_type> const& asset,std::decay_t<typename SF_UINT192::type::value_type> const& shareMPTID,std::decay_t<typename SF_UINT8::type::value_type> const& withdrawalPolicy)
        : LedgerEntryBuilderBase<VaultBuilder>(ltVAULT)
    {
        setPreviousTxnID(previousTxnID);
        setPreviousTxnLgrSeq(previousTxnLgrSeq);
        setSequence(sequence);
        setOwnerNode(ownerNode);
        setOwner(owner);
        setAccount(account);
        setAsset(asset);
        setShareMPTID(shareMPTID);
        setWithdrawalPolicy(withdrawalPolicy);
    }

    /**
     * @brief Construct a VaultBuilder from an existing SLE object.
     * @param sle The existing ledger entry to copy from.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    VaultBuilder(SLE::const_pointer sle)
    {
        if (sle->at(sfLedgerEntryType) != ltVAULT)
        {
            throw std::runtime_error("Invalid ledger entry type for Vault");
        }
        object_ = *sle;
    }

    /**
     * @brief Ledger entry-specific field setters
     */

    /**
     * @brief Set sfPreviousTxnID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setPreviousTxnID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfPreviousTxnID] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnLgrSeq (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setPreviousTxnLgrSeq(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPreviousTxnLgrSeq] = value;
        return *this;
    }

    /**
     * @brief Set sfSequence (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setSequence(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfSequence] = value;
        return *this;
    }

    /**
     * @brief Set sfOwnerNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setOwnerNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfOwnerNode] = value;
        return *this;
    }

    /**
     * @brief Set sfOwner (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setOwner(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfOwner] = value;
        return *this;
    }

    /**
     * @brief Set sfAccount (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAccount(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfAccount] = value;
        return *this;
    }

    /**
     * @brief Set sfData (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setData(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfData] = value;
        return *this;
    }

    /**
     * @brief Set sfAsset (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAsset(std::decay_t<typename SF_ISSUE::type::value_type> const& value)
    {
        object_[sfAsset] = STIssue(sfAsset, value);
        return *this;
    }

    /**
     * @brief Set sfAssetsTotal (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAssetsTotal(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAssetsTotal] = value;
        return *this;
    }

    /**
     * @brief Set sfAssetsAvailable (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAssetsAvailable(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAssetsAvailable] = value;
        return *this;
    }

    /**
     * @brief Set sfAssetsMaximum (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAssetsMaximum(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAssetsMaximum] = value;
        return *this;
    }

    /**
     * @brief Set sfLossUnrealized (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setLossUnrealized(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfLossUnrealized] = value;
        return *this;
    }

    /**
     * @brief Set sfYieldUnrealized (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setYieldUnrealized(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfYieldUnrealized] = value;
        return *this;
    }

    /**
     * @brief Set sfAssetsDeployed (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAssetsDeployed(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAssetsDeployed] = value;
        return *this;
    }

    /**
     * @brief Set sfUnearnedInterest (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setUnearnedInterest(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfUnearnedInterest] = value;
        return *this;
    }

    /**
     * @brief Set sfAccrualRate (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAccrualRate(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAccrualRate] = value;
        return *this;
    }

    /**
     * @brief Set sfAccrualAnchor (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAccrualAnchor(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfAccrualAnchor] = value;
        return *this;
    }

    /**
     * @brief Set sfShareMPTID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setShareMPTID(std::decay_t<typename SF_UINT192::type::value_type> const& value)
    {
        object_[sfShareMPTID] = value;
        return *this;
    }

    /**
     * @brief Set sfWithdrawalPolicy (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setWithdrawalPolicy(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfWithdrawalPolicy] = value;
        return *this;
    }

    /**
     * @brief Set sfAccountingMethod (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setAccountingMethod(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfAccountingMethod] = value;
        return *this;
    }

    /**
     * @brief Set sfScale (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setScale(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfScale] = value;
        return *this;
    }

    /**
     * @brief Set sfLEVersion (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setLEVersion(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfLEVersion] = value;
        return *this;
    }

    /**
     * @brief Set sfVaultKind (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setVaultKind(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfVaultKind] = value;
        return *this;
    }

    /**
     * @brief Set sfSubscriptionDate (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setSubscriptionDate(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfSubscriptionDate] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionDate (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setRedemptionDate(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionDate] = value;
        return *this;
    }

    /**
     * @brief Set sfDealingInterval (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setDealingInterval(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfDealingInterval] = value;
        return *this;
    }

    /**
     * @brief Set sfDealingWindow (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setDealingWindow(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfDealingWindow] = value;
        return *this;
    }

    /**
     * @brief Set sfStruckPrice (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setStruckPrice(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfStruckPrice] = value;
        return *this;
    }

    /**
     * @brief Set sfStruckDepositPrice (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setStruckDepositPrice(std::decay_t<typename SF_NUMBER::type::value_type> const& value)
    {
        object_[sfStruckDepositPrice] = value;
        return *this;
    }

    /**
     * @brief Set sfStruckUntil (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setStruckUntil(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfStruckUntil] = value;
        return *this;
    }

    /**
     * @brief Set sfDepositFee (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setDepositFee(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfDepositFee] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionFee (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setRedemptionFee(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionFee] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionPeriod (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setRedemptionPeriod(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionPeriod] = value;
        return *this;
    }

    /**
     * @brief Set sfTranches (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setTranches(STArray const& value)
    {
        object_.setFieldArray(sfTranches, value);
        return *this;
    }

    /**
     * @brief Set sfTrancheAccrualTime (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setTrancheAccrualTime(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfTrancheAccrualTime] = value;
        return *this;
    }

    /**
     * @brief Set sfManagedPositionCount (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setManagedPositionCount(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfManagedPositionCount] = value;
        return *this;
    }

    /**
     * @brief Set sfMarkHaltUntil (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    VaultBuilder&
    setMarkHaltUntil(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfMarkHaltUntil] = value;
        return *this;
    }

    /**
     * @brief Build and return the completed Vault wrapper.
     * @param index The ledger entry index.
     * @return The constructed ledger entry wrapper.
     */
    Vault
    build(UInt256 const& index)
    {
        return Vault{std::make_shared<SLE>(std::move(object_), index)};
    }
};

}  // namespace xrpl::ledger_entries
