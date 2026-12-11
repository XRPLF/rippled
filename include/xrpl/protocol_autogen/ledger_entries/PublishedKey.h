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

class PublishedKeyBuilder;

/**
 * @brief Ledger Entry: PublishedKey
 *
 * Type: ltPUBLISHED_KEY (0x0092)
 * RPC Name: published_key
 *
 * Immutable wrapper around SLE providing type-safe field access.
 * Use PublishedKeyBuilder to construct new ledger entries.
 */
class PublishedKey : public LedgerEntryBase
{
public:
    static constexpr LedgerEntryType entryType = ltPUBLISHED_KEY;

    /**
     * @brief Construct a PublishedKey ledger entry wrapper from an existing SLE object.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    explicit PublishedKey(SLE::const_pointer sle)
        : LedgerEntryBase(std::move(sle))
    {
        // Verify ledger entry type
        if (sle_->getType() != entryType)
        {
            throw std::runtime_error("Invalid ledger entry type for PublishedKey");
        }
    }

    // Ledger entry-specific field getters

    /**
     * @brief Get sfPublicKeyType (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT8::type::value_type
    getPublicKeyType() const
    {
        return this->sle_->at(sfPublicKeyType);
    }

    /**
     * @brief Get sfPublicKeyData (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_VL::type::value_type
    getPublicKeyData() const
    {
        return this->sle_->at(sfPublicKeyData);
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
 * @brief Builder for PublishedKey ledger entries.
 *
 * Provides a fluent interface for constructing ledger entries with method chaining.
 * Uses STObject internally for flexible ledger entry construction.
 * Inherits common field setters from LedgerEntryBuilderBase.
 */
class PublishedKeyBuilder : public LedgerEntryBuilderBase<PublishedKeyBuilder>
{
public:
    /**
     * @brief Construct a new PublishedKeyBuilder with required fields.
     * @param publicKeyType The sfPublicKeyType field value.
     * @param publicKeyData The sfPublicKeyData field value.
     * @param owner The sfOwner field value.
     * @param ownerNode The sfOwnerNode field value.
     * @param previousTxnID The sfPreviousTxnID field value.
     * @param previousTxnLgrSeq The sfPreviousTxnLgrSeq field value.
     */
    PublishedKeyBuilder(std::decay_t<typename SF_UINT8::type::value_type> const& publicKeyType,std::decay_t<typename SF_VL::type::value_type> const& publicKeyData,std::decay_t<typename SF_ACCOUNT::type::value_type> const& owner,std::decay_t<typename SF_UINT64::type::value_type> const& ownerNode,std::decay_t<typename SF_UINT256::type::value_type> const& previousTxnID,std::decay_t<typename SF_UINT32::type::value_type> const& previousTxnLgrSeq)
        : LedgerEntryBuilderBase<PublishedKeyBuilder>(ltPUBLISHED_KEY)
    {
        setPublicKeyType(publicKeyType);
        setPublicKeyData(publicKeyData);
        setOwner(owner);
        setOwnerNode(ownerNode);
        setPreviousTxnID(previousTxnID);
        setPreviousTxnLgrSeq(previousTxnLgrSeq);
    }

    /**
     * @brief Construct a PublishedKeyBuilder from an existing SLE object.
     * @param sle The existing ledger entry to copy from.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    PublishedKeyBuilder(SLE::const_pointer sle)
    {
        if (sle->at(sfLedgerEntryType) != ltPUBLISHED_KEY)
        {
            throw std::runtime_error("Invalid ledger entry type for PublishedKey");
        }
        object_ = *sle;
    }

    /**
     * @brief Ledger entry-specific field setters
     */

    /**
     * @brief Set sfPublicKeyType (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PublishedKeyBuilder&
    setPublicKeyType(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfPublicKeyType] = value;
        return *this;
    }

    /**
     * @brief Set sfPublicKeyData (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PublishedKeyBuilder&
    setPublicKeyData(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfPublicKeyData] = value;
        return *this;
    }

    /**
     * @brief Set sfOwner (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PublishedKeyBuilder&
    setOwner(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfOwner] = value;
        return *this;
    }

    /**
     * @brief Set sfOwnerNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PublishedKeyBuilder&
    setOwnerNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfOwnerNode] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PublishedKeyBuilder&
    setPreviousTxnID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfPreviousTxnID] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnLgrSeq (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PublishedKeyBuilder&
    setPreviousTxnLgrSeq(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPreviousTxnLgrSeq] = value;
        return *this;
    }

    /**
     * @brief Build and return the completed PublishedKey wrapper.
     * @param index The ledger entry index.
     * @return The constructed ledger entry wrapper.
     */
    PublishedKey
    build(UInt256 const& index)
    {
        return PublishedKey{std::make_shared<SLE>(std::move(object_), index)};
    }
};

}  // namespace xrpl::ledger_entries
