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

class OptionOfferBuilder;

/**
 * @brief Ledger Entry: OptionOffer
 *
 * Type: ltOPTION_OFFER (0x0219)
 * RPC Name: option_offer
 *
 * Immutable wrapper around SLE providing type-safe field access.
 * Use OptionOfferBuilder to construct new ledger entries.
 */
class OptionOffer : public LedgerEntryBase
{
public:
    static constexpr LedgerEntryType entryType = ltOPTION_OFFER;

    /**
     * @brief Construct a OptionOffer ledger entry wrapper from an existing SLE object.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    explicit OptionOffer(SLE::const_pointer sle)
        : LedgerEntryBase(std::move(sle))
    {
        // Verify ledger entry type
        if (sle_->getType() != entryType)
        {
            throw std::runtime_error("Invalid ledger entry type for OptionOffer");
        }
    }

    // Ledger entry-specific field getters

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
     * @brief Get sfStrikePrice (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_AMOUNT::type::value_type
    getStrikePrice() const
    {
        return this->sle_->at(sfStrikePrice);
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
     * @brief Get sfExpiration (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT32::type::value_type
    getExpiration() const
    {
        return this->sle_->at(sfExpiration);
    }

    /**
     * @brief Get sfPremium (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_AMOUNT::type::value_type
    getPremium() const
    {
        return this->sle_->at(sfPremium);
    }

    /**
     * @brief Get sfQuantity (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT32::type::value_type
    getQuantity() const
    {
        return this->sle_->at(sfQuantity);
    }

    /**
     * @brief Get sfAmount (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_AMOUNT::type::value_type>
    getAmount() const
    {
        if (hasAmount())
            return this->sle_->at(sfAmount);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAmount() const
    {
        return this->sle_->isFieldPresent(sfAmount);
    }

    /**
     * @brief Get sfOpenInterest (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getOpenInterest() const
    {
        if (hasOpenInterest())
            return this->sle_->at(sfOpenInterest);
        return std::nullopt;
    }

    /**
     * @brief Check if sfOpenInterest is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasOpenInterest() const
    {
        return this->sle_->isFieldPresent(sfOpenInterest);
    }

    /**
     * @brief Get sfSealedOptions (SoeOptional)
     * @note This is an untyped field (unknown).
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    std::optional<std::reference_wrapper<STArray const>>
    getSealedOptions() const
    {
        if (this->sle_->isFieldPresent(sfSealedOptions))
            return this->sle_->getFieldArray(sfSealedOptions);
        return std::nullopt;
    }

    /**
     * @brief Check if sfSealedOptions is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasSealedOptions() const
    {
        return this->sle_->isFieldPresent(sfSealedOptions);
    }

    /**
     * @brief Get sfBookDirectory (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT256::type::value_type
    getBookDirectory() const
    {
        return this->sle_->at(sfBookDirectory);
    }

    /**
     * @brief Get sfBookNode (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT64::type::value_type
    getBookNode() const
    {
        return this->sle_->at(sfBookNode);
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
 * @brief Builder for OptionOffer ledger entries.
 *
 * Provides a fluent interface for constructing ledger entries with method chaining.
 * Uses STObject internally for flexible ledger entry construction.
 * Inherits common field setters from LedgerEntryBuilderBase.
 */
class OptionOfferBuilder : public LedgerEntryBuilderBase<OptionOfferBuilder>
{
public:
    /**
     * @brief Construct a new OptionOfferBuilder with required fields.
     * @param owner The sfOwner field value.
     * @param ownerNode The sfOwnerNode field value.
     * @param strikePrice The sfStrikePrice field value.
     * @param asset The sfAsset field value.
     * @param expiration The sfExpiration field value.
     * @param premium The sfPremium field value.
     * @param quantity The sfQuantity field value.
     * @param bookDirectory The sfBookDirectory field value.
     * @param bookNode The sfBookNode field value.
     * @param previousTxnID The sfPreviousTxnID field value.
     * @param previousTxnLgrSeq The sfPreviousTxnLgrSeq field value.
     */
    OptionOfferBuilder(std::decay_t<typename SF_ACCOUNT::type::value_type> const& owner,std::decay_t<typename SF_UINT64::type::value_type> const& ownerNode,std::decay_t<typename SF_AMOUNT::type::value_type> const& strikePrice,std::decay_t<typename SF_ISSUE::type::value_type> const& asset,std::decay_t<typename SF_UINT32::type::value_type> const& expiration,std::decay_t<typename SF_AMOUNT::type::value_type> const& premium,std::decay_t<typename SF_UINT32::type::value_type> const& quantity,std::decay_t<typename SF_UINT256::type::value_type> const& bookDirectory,std::decay_t<typename SF_UINT64::type::value_type> const& bookNode,std::decay_t<typename SF_UINT256::type::value_type> const& previousTxnID,std::decay_t<typename SF_UINT32::type::value_type> const& previousTxnLgrSeq)
        : LedgerEntryBuilderBase<OptionOfferBuilder>(ltOPTION_OFFER)
    {
        setOwner(owner);
        setOwnerNode(ownerNode);
        setStrikePrice(strikePrice);
        setAsset(asset);
        setExpiration(expiration);
        setPremium(premium);
        setQuantity(quantity);
        setBookDirectory(bookDirectory);
        setBookNode(bookNode);
        setPreviousTxnID(previousTxnID);
        setPreviousTxnLgrSeq(previousTxnLgrSeq);
    }

    /**
     * @brief Construct a OptionOfferBuilder from an existing SLE object.
     * @param sle The existing ledger entry to copy from.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    OptionOfferBuilder(SLE::const_pointer sle)
    {
        if (sle->at(sfLedgerEntryType) != ltOPTION_OFFER)
        {
            throw std::runtime_error("Invalid ledger entry type for OptionOffer");
        }
        object_ = *sle;
    }

    /**
     * @brief Ledger entry-specific field setters
     */

    /**
     * @brief Set sfOwner (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setOwner(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfOwner] = value;
        return *this;
    }

    /**
     * @brief Set sfOwnerNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setOwnerNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfOwnerNode] = value;
        return *this;
    }

    /**
     * @brief Set sfStrikePrice (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setStrikePrice(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfStrikePrice] = value;
        return *this;
    }

    /**
     * @brief Set sfAsset (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setAsset(std::decay_t<typename SF_ISSUE::type::value_type> const& value)
    {
        object_[sfAsset] = STIssue(sfAsset, value);
        return *this;
    }

    /**
     * @brief Set sfExpiration (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setExpiration(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfExpiration] = value;
        return *this;
    }

    /**
     * @brief Set sfPremium (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setPremium(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfPremium] = value;
        return *this;
    }

    /**
     * @brief Set sfQuantity (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setQuantity(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfQuantity] = value;
        return *this;
    }

    /**
     * @brief Set sfAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setAmount(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfOpenInterest (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setOpenInterest(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfOpenInterest] = value;
        return *this;
    }

    /**
     * @brief Set sfSealedOptions (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setSealedOptions(STArray const& value)
    {
        object_.setFieldArray(sfSealedOptions, value);
        return *this;
    }

    /**
     * @brief Set sfBookDirectory (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setBookDirectory(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfBookDirectory] = value;
        return *this;
    }

    /**
     * @brief Set sfBookNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setBookNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfBookNode] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setPreviousTxnID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfPreviousTxnID] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnLgrSeq (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionOfferBuilder&
    setPreviousTxnLgrSeq(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPreviousTxnLgrSeq] = value;
        return *this;
    }

    /**
     * @brief Build and return the completed OptionOffer wrapper.
     * @param index The ledger entry index.
     * @return The constructed ledger entry wrapper.
     */
    OptionOffer
    build(UInt256 const& index)
    {
        return OptionOffer{std::make_shared<SLE>(std::move(object_), index)};
    }
};

}  // namespace xrpl::ledger_entries
