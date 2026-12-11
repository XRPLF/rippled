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

class ManifestBuilder;

/**
 * @brief Ledger Entry: Manifest
 *
 * Type: ltMANIFEST (0x004D)
 * RPC Name: manifest_entry
 *
 * Immutable wrapper around SLE providing type-safe field access.
 * Use ManifestBuilder to construct new ledger entries.
 */
class Manifest : public LedgerEntryBase
{
public:
    static constexpr LedgerEntryType entryType = ltMANIFEST;

    /**
     * @brief Construct a Manifest ledger entry wrapper from an existing SLE object.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    explicit Manifest(SLE::const_pointer sle)
        : LedgerEntryBase(std::move(sle))
    {
        // Verify ledger entry type
        if (sle_->getType() != entryType)
        {
            throw std::runtime_error("Invalid ledger entry type for Manifest");
        }
    }

    // Ledger entry-specific field getters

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
     * @brief Get sfPublicKey (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_VL::type::value_type
    getPublicKey() const
    {
        return this->sle_->at(sfPublicKey);
    }

    /**
     * @brief Get sfSigningPubKey (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getSigningPubKey() const
    {
        if (hasSigningPubKey())
            return this->sle_->at(sfSigningPubKey);
        return std::nullopt;
    }

    /**
     * @brief Check if sfSigningPubKey is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasSigningPubKey() const
    {
        return this->sle_->isFieldPresent(sfSigningPubKey);
    }

    /**
     * @brief Get sfMasterKeyForm (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getMasterKeyForm() const
    {
        if (hasMasterKeyForm())
            return this->sle_->at(sfMasterKeyForm);
        return std::nullopt;
    }

    /**
     * @brief Check if sfMasterKeyForm is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasMasterKeyForm() const
    {
        return this->sle_->isFieldPresent(sfMasterKeyForm);
    }

    /**
     * @brief Get sfSigningKeyForm (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getSigningKeyForm() const
    {
        if (hasSigningKeyForm())
            return this->sle_->at(sfSigningKeyForm);
        return std::nullopt;
    }

    /**
     * @brief Check if sfSigningKeyForm is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasSigningKeyForm() const
    {
        return this->sle_->isFieldPresent(sfSigningKeyForm);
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
     * @brief Get sfDomain (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getDomain() const
    {
        if (hasDomain())
            return this->sle_->at(sfDomain);
        return std::nullopt;
    }

    /**
     * @brief Check if sfDomain is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasDomain() const
    {
        return this->sle_->isFieldPresent(sfDomain);
    }

    /**
     * @brief Get sfMasterSignature (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_VL::type::value_type
    getMasterSignature() const
    {
        return this->sle_->at(sfMasterSignature);
    }

    /**
     * @brief Get sfSignature (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getSignature() const
    {
        if (hasSignature())
            return this->sle_->at(sfSignature);
        return std::nullopt;
    }

    /**
     * @brief Check if sfSignature is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasSignature() const
    {
        return this->sle_->isFieldPresent(sfSignature);
    }

    /**
     * @brief Get sfManifestID (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT256::type::value_type>
    getManifestID() const
    {
        if (hasManifestID())
            return this->sle_->at(sfManifestID);
        return std::nullopt;
    }

    /**
     * @brief Check if sfManifestID is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasManifestID() const
    {
        return this->sle_->isFieldPresent(sfManifestID);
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
};

/**
 * @brief Builder for Manifest ledger entries.
 *
 * Provides a fluent interface for constructing ledger entries with method chaining.
 * Uses STObject internally for flexible ledger entry construction.
 * Inherits common field setters from LedgerEntryBuilderBase.
 */
class ManifestBuilder : public LedgerEntryBuilderBase<ManifestBuilder>
{
public:
    /**
     * @brief Construct a new ManifestBuilder with required fields.
     * @param account The sfAccount field value.
     * @param publicKey The sfPublicKey field value.
     * @param sequence The sfSequence field value.
     * @param masterSignature The sfMasterSignature field value.
     * @param ownerNode The sfOwnerNode field value.
     * @param previousTxnID The sfPreviousTxnID field value.
     * @param previousTxnLgrSeq The sfPreviousTxnLgrSeq field value.
     */
    ManifestBuilder(std::decay_t<typename SF_ACCOUNT::type::value_type> const& account,std::decay_t<typename SF_VL::type::value_type> const& publicKey,std::decay_t<typename SF_UINT32::type::value_type> const& sequence,std::decay_t<typename SF_VL::type::value_type> const& masterSignature,std::decay_t<typename SF_UINT64::type::value_type> const& ownerNode,std::decay_t<typename SF_UINT256::type::value_type> const& previousTxnID,std::decay_t<typename SF_UINT32::type::value_type> const& previousTxnLgrSeq)
        : LedgerEntryBuilderBase<ManifestBuilder>(ltMANIFEST)
    {
        setAccount(account);
        setPublicKey(publicKey);
        setSequence(sequence);
        setMasterSignature(masterSignature);
        setOwnerNode(ownerNode);
        setPreviousTxnID(previousTxnID);
        setPreviousTxnLgrSeq(previousTxnLgrSeq);
    }

    /**
     * @brief Construct a ManifestBuilder from an existing SLE object.
     * @param sle The existing ledger entry to copy from.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    ManifestBuilder(SLE::const_pointer sle)
    {
        if (sle->at(sfLedgerEntryType) != ltMANIFEST)
        {
            throw std::runtime_error("Invalid ledger entry type for Manifest");
        }
        object_ = *sle;
    }

    /**
     * @brief Ledger entry-specific field setters
     */

    /**
     * @brief Set sfAccount (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setAccount(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfAccount] = value;
        return *this;
    }

    /**
     * @brief Set sfPublicKey (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setPublicKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfPublicKey] = value;
        return *this;
    }

    /**
     * @brief Set sfSigningPubKey (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setSigningPubKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfSigningPubKey] = value;
        return *this;
    }

    /**
     * @brief Set sfMasterKeyForm (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setMasterKeyForm(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfMasterKeyForm] = value;
        return *this;
    }

    /**
     * @brief Set sfSigningKeyForm (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setSigningKeyForm(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfSigningKeyForm] = value;
        return *this;
    }

    /**
     * @brief Set sfSequence (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setSequence(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfSequence] = value;
        return *this;
    }

    /**
     * @brief Set sfDomain (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setDomain(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfDomain] = value;
        return *this;
    }

    /**
     * @brief Set sfMasterSignature (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setMasterSignature(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfMasterSignature] = value;
        return *this;
    }

    /**
     * @brief Set sfSignature (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setSignature(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfSignature] = value;
        return *this;
    }

    /**
     * @brief Set sfManifestID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setManifestID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfManifestID] = value;
        return *this;
    }

    /**
     * @brief Set sfOwnerNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setOwnerNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfOwnerNode] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setPreviousTxnID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfPreviousTxnID] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnLgrSeq (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    ManifestBuilder&
    setPreviousTxnLgrSeq(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPreviousTxnLgrSeq] = value;
        return *this;
    }

    /**
     * @brief Build and return the completed Manifest wrapper.
     * @param index The ledger entry index.
     * @return The constructed ledger entry wrapper.
     */
    Manifest
    build(UInt256 const& index)
    {
        return Manifest{std::make_shared<SLE>(std::move(object_), index)};
    }
};

}  // namespace xrpl::ledger_entries
