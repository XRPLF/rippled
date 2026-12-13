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

class PQPublicKeyBuilder;

/**
 * @brief Ledger Entry: PQPublicKey
 *
 * Type: ltPQ_PUBLIC_KEY (0x0214)
 * RPC Name: pq_public_key
 *
 * Immutable wrapper around SLE providing type-safe field access.
 * Use PQPublicKeyBuilder to construct new ledger entries.
 */
class PQPublicKey : public LedgerEntryBase
{
public:
    static constexpr LedgerEntryType entryType = ltPQ_PUBLIC_KEY;

    /**
     * @brief Construct a PQPublicKey ledger entry wrapper from an existing SLE object.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    explicit PQPublicKey(SLE::const_pointer sle)
        : LedgerEntryBase(std::move(sle))
    {
        // Verify ledger entry type
        if (sle_->getType() != entryType)
        {
            throw std::runtime_error("Invalid ledger entry type for PQPublicKey");
        }
    }

    // Ledger entry-specific field getters

    /**
     * @brief Get sfPQPublicKeyType (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT8::type::value_type
    getPQPublicKeyType() const
    {
        return this->sle_->at(sfPQPublicKeyType);
    }

    /**
     * @brief Get sfPQPublicKeyData (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_VL::type::value_type
    getPQPublicKeyData() const
    {
        return this->sle_->at(sfPQPublicKeyData);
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
 * @brief Builder for PQPublicKey ledger entries.
 *
 * Provides a fluent interface for constructing ledger entries with method chaining.
 * Uses STObject internally for flexible ledger entry construction.
 * Inherits common field setters from LedgerEntryBuilderBase.
 */
class PQPublicKeyBuilder : public LedgerEntryBuilderBase<PQPublicKeyBuilder>
{
public:
    /**
     * @brief Construct a new PQPublicKeyBuilder with required fields.
     * @param pQPublicKeyType The sfPQPublicKeyType field value.
     * @param pQPublicKeyData The sfPQPublicKeyData field value.
     * @param owner The sfOwner field value.
     * @param ownerNode The sfOwnerNode field value.
     * @param previousTxnID The sfPreviousTxnID field value.
     * @param previousTxnLgrSeq The sfPreviousTxnLgrSeq field value.
     */
    PQPublicKeyBuilder(std::decay_t<typename SF_UINT8::type::value_type> const& pQPublicKeyType,std::decay_t<typename SF_VL::type::value_type> const& pQPublicKeyData,std::decay_t<typename SF_ACCOUNT::type::value_type> const& owner,std::decay_t<typename SF_UINT64::type::value_type> const& ownerNode,std::decay_t<typename SF_UINT256::type::value_type> const& previousTxnID,std::decay_t<typename SF_UINT32::type::value_type> const& previousTxnLgrSeq)
        : LedgerEntryBuilderBase<PQPublicKeyBuilder>(ltPQ_PUBLIC_KEY)
    {
        setPQPublicKeyType(pQPublicKeyType);
        setPQPublicKeyData(pQPublicKeyData);
        setOwner(owner);
        setOwnerNode(ownerNode);
        setPreviousTxnID(previousTxnID);
        setPreviousTxnLgrSeq(previousTxnLgrSeq);
    }

    /**
     * @brief Construct a PQPublicKeyBuilder from an existing SLE object.
     * @param sle The existing ledger entry to copy from.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    PQPublicKeyBuilder(SLE::const_pointer sle)
    {
        if (sle->at(sfLedgerEntryType) != ltPQ_PUBLIC_KEY)
        {
            throw std::runtime_error("Invalid ledger entry type for PQPublicKey");
        }
        object_ = *sle;
    }

    /**
     * @brief Ledger entry-specific field setters
     */

    /**
     * @brief Set sfPQPublicKeyType (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PQPublicKeyBuilder&
    setPQPublicKeyType(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfPQPublicKeyType] = value;
        return *this;
    }

    /**
     * @brief Set sfPQPublicKeyData (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PQPublicKeyBuilder&
    setPQPublicKeyData(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfPQPublicKeyData] = value;
        return *this;
    }

    /**
     * @brief Set sfOwner (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PQPublicKeyBuilder&
    setOwner(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfOwner] = value;
        return *this;
    }

    /**
     * @brief Set sfOwnerNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PQPublicKeyBuilder&
    setOwnerNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfOwnerNode] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PQPublicKeyBuilder&
    setPreviousTxnID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfPreviousTxnID] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnLgrSeq (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PQPublicKeyBuilder&
    setPreviousTxnLgrSeq(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPreviousTxnLgrSeq] = value;
        return *this;
    }

    /**
     * @brief Build and return the completed PQPublicKey wrapper.
     * @param index The ledger entry index.
     * @return The constructed ledger entry wrapper.
     */
    PQPublicKey
    build(UInt256 const& index)
    {
        return PQPublicKey{std::make_shared<SLE>(std::move(object_), index)};
    }
};

}  // namespace xrpl::ledger_entries
