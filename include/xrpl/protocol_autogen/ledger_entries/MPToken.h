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

class MPTokenBuilder;

/**
 * @brief Ledger Entry: MPToken
 *
 * Type: ltMPTOKEN (0x007f)
 * RPC Name: mptoken
 *
 * Immutable wrapper around SLE providing type-safe field access.
 * Use MPTokenBuilder to construct new ledger entries.
 */
class MPToken : public LedgerEntryBase
{
public:
    static constexpr LedgerEntryType entryType = ltMPTOKEN;

    /**
     * @brief Construct a MPToken ledger entry wrapper from an existing SLE object.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    explicit MPToken(SLE::const_pointer sle)
        : LedgerEntryBase(std::move(sle))
    {
        // Verify ledger entry type
        if (sle_->getType() != entryType)
        {
            throw std::runtime_error("Invalid ledger entry type for MPToken");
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
     * @brief Get sfMPTokenIssuanceID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT192::type::value_type
    getMPTokenIssuanceID() const
    {
        return this->sle_->at(sfMPTokenIssuanceID);
    }

    /**
     * @brief Get sfMPTAmount (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT64::type::value_type>
    getMPTAmount() const
    {
        if (hasMPTAmount())
            return this->sle_->at(sfMPTAmount);
        return std::nullopt;
    }

    /**
     * @brief Check if sfMPTAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasMPTAmount() const
    {
        return this->sle_->isFieldPresent(sfMPTAmount);
    }

    /**
     * @brief Get sfLockedAmount (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT64::type::value_type>
    getLockedAmount() const
    {
        if (hasLockedAmount())
            return this->sle_->at(sfLockedAmount);
        return std::nullopt;
    }

    /**
     * @brief Check if sfLockedAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasLockedAmount() const
    {
        return this->sle_->isFieldPresent(sfLockedAmount);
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

    /**
     * @brief Get sfConfidentialBalanceInbox (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getConfidentialBalanceInbox() const
    {
        if (hasConfidentialBalanceInbox())
            return this->sle_->at(sfConfidentialBalanceInbox);
        return std::nullopt;
    }

    /**
     * @brief Check if sfConfidentialBalanceInbox is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasConfidentialBalanceInbox() const
    {
        return this->sle_->isFieldPresent(sfConfidentialBalanceInbox);
    }

    /**
     * @brief Get sfConfidentialBalanceSpending (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getConfidentialBalanceSpending() const
    {
        if (hasConfidentialBalanceSpending())
            return this->sle_->at(sfConfidentialBalanceSpending);
        return std::nullopt;
    }

    /**
     * @brief Check if sfConfidentialBalanceSpending is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasConfidentialBalanceSpending() const
    {
        return this->sle_->isFieldPresent(sfConfidentialBalanceSpending);
    }

    /**
     * @brief Get sfConfidentialBalanceVersion (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getConfidentialBalanceVersion() const
    {
        if (hasConfidentialBalanceVersion())
            return this->sle_->at(sfConfidentialBalanceVersion);
        return std::nullopt;
    }

    /**
     * @brief Check if sfConfidentialBalanceVersion is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasConfidentialBalanceVersion() const
    {
        return this->sle_->isFieldPresent(sfConfidentialBalanceVersion);
    }

    /**
     * @brief Get sfConfidentialAdds (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT8::type::value_type>
    getConfidentialAdds() const
    {
        if (hasConfidentialAdds())
            return this->sle_->at(sfConfidentialAdds);
        return std::nullopt;
    }

    /**
     * @brief Check if sfConfidentialAdds is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasConfidentialAdds() const
    {
        return this->sle_->isFieldPresent(sfConfidentialAdds);
    }

    /**
     * @brief Get sfIssuerEncryptedBalance (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getIssuerEncryptedBalance() const
    {
        if (hasIssuerEncryptedBalance())
            return this->sle_->at(sfIssuerEncryptedBalance);
        return std::nullopt;
    }

    /**
     * @brief Check if sfIssuerEncryptedBalance is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasIssuerEncryptedBalance() const
    {
        return this->sle_->isFieldPresent(sfIssuerEncryptedBalance);
    }

    /**
     * @brief Get sfAuditorEncryptedBalance (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getAuditorEncryptedBalance() const
    {
        if (hasAuditorEncryptedBalance())
            return this->sle_->at(sfAuditorEncryptedBalance);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAuditorEncryptedBalance is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAuditorEncryptedBalance() const
    {
        return this->sle_->isFieldPresent(sfAuditorEncryptedBalance);
    }

    /**
     * @brief Get sfIssuerKeyMirrorEpoch (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getIssuerKeyMirrorEpoch() const
    {
        if (hasIssuerKeyMirrorEpoch())
            return this->sle_->at(sfIssuerKeyMirrorEpoch);
        return std::nullopt;
    }

    /**
     * @brief Check if sfIssuerKeyMirrorEpoch is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasIssuerKeyMirrorEpoch() const
    {
        return this->sle_->isFieldPresent(sfIssuerKeyMirrorEpoch);
    }

    /**
     * @brief Get sfAuditorKeyMirrorEpoch (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getAuditorKeyMirrorEpoch() const
    {
        if (hasAuditorKeyMirrorEpoch())
            return this->sle_->at(sfAuditorKeyMirrorEpoch);
        return std::nullopt;
    }

    /**
     * @brief Check if sfAuditorKeyMirrorEpoch is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasAuditorKeyMirrorEpoch() const
    {
        return this->sle_->isFieldPresent(sfAuditorKeyMirrorEpoch);
    }

    /**
     * @brief Get sfIssuerMirrorEncryptionKey (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getIssuerMirrorEncryptionKey() const
    {
        if (hasIssuerMirrorEncryptionKey())
            return this->sle_->at(sfIssuerMirrorEncryptionKey);
        return std::nullopt;
    }

    /**
     * @brief Check if sfIssuerMirrorEncryptionKey is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasIssuerMirrorEncryptionKey() const
    {
        return this->sle_->isFieldPresent(sfIssuerMirrorEncryptionKey);
    }

    /**
     * @brief Get sfHolderEncryptionKey (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getHolderEncryptionKey() const
    {
        if (hasHolderEncryptionKey())
            return this->sle_->at(sfHolderEncryptionKey);
        return std::nullopt;
    }

    /**
     * @brief Check if sfHolderEncryptionKey is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasHolderEncryptionKey() const
    {
        return this->sle_->isFieldPresent(sfHolderEncryptionKey);
    }

    /**
     * @brief Get sfRecoveryKey (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getRecoveryKey() const
    {
        if (hasRecoveryKey())
            return this->sle_->at(sfRecoveryKey);
        return std::nullopt;
    }

    /**
     * @brief Check if sfRecoveryKey is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasRecoveryKey() const
    {
        return this->sle_->isFieldPresent(sfRecoveryKey);
    }

    /**
     * @brief Get sfRedemptionAfter (SoeDefault)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT32::type::value_type>
    getRedemptionAfter() const
    {
        if (hasRedemptionAfter())
            return this->sle_->at(sfRedemptionAfter);
        return std::nullopt;
    }

    /**
     * @brief Check if sfRedemptionAfter is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasRedemptionAfter() const
    {
        return this->sle_->isFieldPresent(sfRedemptionAfter);
    }

    /**
     * @brief Get sfFirewallLimit (SoeOptional)
     * @note This is an untyped field (unknown).
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    std::optional<STObject>
    getFirewallLimit() const
    {
        if (this->sle_->isFieldPresent(sfFirewallLimit))
            return this->sle_->getFieldObject(sfFirewallLimit);
        return std::nullopt;
    }

    /**
     * @brief Check if sfFirewallLimit is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasFirewallLimit() const
    {
        return this->sle_->isFieldPresent(sfFirewallLimit);
    }

    /**
     * @brief Get sfVoteLockedAmount (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT64::type::value_type>
    getVoteLockedAmount() const
    {
        if (hasVoteLockedAmount())
            return this->sle_->at(sfVoteLockedAmount);
        return std::nullopt;
    }

    /**
     * @brief Check if sfVoteLockedAmount is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasVoteLockedAmount() const
    {
        return this->sle_->isFieldPresent(sfVoteLockedAmount);
    }

    /**
     * @brief Get sfBallotID (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT256::type::value_type>
    getBallotID() const
    {
        if (hasBallotID())
            return this->sle_->at(sfBallotID);
        return std::nullopt;
    }

    /**
     * @brief Check if sfBallotID is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasBallotID() const
    {
        return this->sle_->isFieldPresent(sfBallotID);
    }

    /**
     * @brief Get sfCouponAccrued (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_AMOUNT::type::value_type>
    getCouponAccrued() const
    {
        if (hasCouponAccrued())
            return this->sle_->at(sfCouponAccrued);
        return std::nullopt;
    }

    /**
     * @brief Check if sfCouponAccrued is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasCouponAccrued() const
    {
        return this->sle_->isFieldPresent(sfCouponAccrued);
    }

    /**
     * @brief Get sfCouponIndex (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_AMOUNT::type::value_type>
    getCouponIndex() const
    {
        if (hasCouponIndex())
            return this->sle_->at(sfCouponIndex);
        return std::nullopt;
    }

    /**
     * @brief Check if sfCouponIndex is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasCouponIndex() const
    {
        return this->sle_->isFieldPresent(sfCouponIndex);
    }
};

/**
 * @brief Builder for MPToken ledger entries.
 *
 * Provides a fluent interface for constructing ledger entries with method chaining.
 * Uses STObject internally for flexible ledger entry construction.
 * Inherits common field setters from LedgerEntryBuilderBase.
 */
class MPTokenBuilder : public LedgerEntryBuilderBase<MPTokenBuilder>
{
public:
    /**
     * @brief Construct a new MPTokenBuilder with required fields.
     * @param account The sfAccount field value.
     * @param mPTokenIssuanceID The sfMPTokenIssuanceID field value.
     * @param ownerNode The sfOwnerNode field value.
     * @param previousTxnID The sfPreviousTxnID field value.
     * @param previousTxnLgrSeq The sfPreviousTxnLgrSeq field value.
     */
    MPTokenBuilder(std::decay_t<typename SF_ACCOUNT::type::value_type> const& account,std::decay_t<typename SF_UINT192::type::value_type> const& mPTokenIssuanceID,std::decay_t<typename SF_UINT64::type::value_type> const& ownerNode,std::decay_t<typename SF_UINT256::type::value_type> const& previousTxnID,std::decay_t<typename SF_UINT32::type::value_type> const& previousTxnLgrSeq)
        : LedgerEntryBuilderBase<MPTokenBuilder>(ltMPTOKEN)
    {
        setAccount(account);
        setMPTokenIssuanceID(mPTokenIssuanceID);
        setOwnerNode(ownerNode);
        setPreviousTxnID(previousTxnID);
        setPreviousTxnLgrSeq(previousTxnLgrSeq);
    }

    /**
     * @brief Construct a MPTokenBuilder from an existing SLE object.
     * @param sle The existing ledger entry to copy from.
     * @throws std::runtime_error if the ledger entry type doesn't match.
     */
    MPTokenBuilder(SLE::const_pointer sle)
    {
        if (sle->at(sfLedgerEntryType) != ltMPTOKEN)
        {
            throw std::runtime_error("Invalid ledger entry type for MPToken");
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
    MPTokenBuilder&
    setAccount(std::decay_t<typename SF_ACCOUNT::type::value_type> const& value)
    {
        object_[sfAccount] = value;
        return *this;
    }

    /**
     * @brief Set sfMPTokenIssuanceID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setMPTokenIssuanceID(std::decay_t<typename SF_UINT192::type::value_type> const& value)
    {
        object_[sfMPTokenIssuanceID] = value;
        return *this;
    }

    /**
     * @brief Set sfMPTAmount (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setMPTAmount(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfMPTAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfLockedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setLockedAmount(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfLockedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfOwnerNode (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setOwnerNode(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfOwnerNode] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setPreviousTxnID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfPreviousTxnID] = value;
        return *this;
    }

    /**
     * @brief Set sfPreviousTxnLgrSeq (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setPreviousTxnLgrSeq(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfPreviousTxnLgrSeq] = value;
        return *this;
    }

    /**
     * @brief Set sfConfidentialBalanceInbox (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setConfidentialBalanceInbox(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfConfidentialBalanceInbox] = value;
        return *this;
    }

    /**
     * @brief Set sfConfidentialBalanceSpending (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setConfidentialBalanceSpending(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfConfidentialBalanceSpending] = value;
        return *this;
    }

    /**
     * @brief Set sfConfidentialBalanceVersion (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setConfidentialBalanceVersion(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfConfidentialBalanceVersion] = value;
        return *this;
    }

    /**
     * @brief Set sfConfidentialAdds (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setConfidentialAdds(std::decay_t<typename SF_UINT8::type::value_type> const& value)
    {
        object_[sfConfidentialAdds] = value;
        return *this;
    }

    /**
     * @brief Set sfIssuerEncryptedBalance (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setIssuerEncryptedBalance(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfIssuerEncryptedBalance] = value;
        return *this;
    }

    /**
     * @brief Set sfAuditorEncryptedBalance (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setAuditorEncryptedBalance(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfAuditorEncryptedBalance] = value;
        return *this;
    }

    /**
     * @brief Set sfIssuerKeyMirrorEpoch (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setIssuerKeyMirrorEpoch(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfIssuerKeyMirrorEpoch] = value;
        return *this;
    }

    /**
     * @brief Set sfAuditorKeyMirrorEpoch (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setAuditorKeyMirrorEpoch(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfAuditorKeyMirrorEpoch] = value;
        return *this;
    }

    /**
     * @brief Set sfIssuerMirrorEncryptionKey (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setIssuerMirrorEncryptionKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfIssuerMirrorEncryptionKey] = value;
        return *this;
    }

    /**
     * @brief Set sfHolderEncryptionKey (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setHolderEncryptionKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfHolderEncryptionKey] = value;
        return *this;
    }

    /**
     * @brief Set sfRecoveryKey (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setRecoveryKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfRecoveryKey] = value;
        return *this;
    }

    /**
     * @brief Set sfRedemptionAfter (SoeDefault)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setRedemptionAfter(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfRedemptionAfter] = value;
        return *this;
    }

    /**
     * @brief Set sfFirewallLimit (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setFirewallLimit(STObject const& value)
    {
        object_.setFieldObject(sfFirewallLimit, value);
        return *this;
    }

    /**
     * @brief Set sfVoteLockedAmount (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setVoteLockedAmount(std::decay_t<typename SF_UINT64::type::value_type> const& value)
    {
        object_[sfVoteLockedAmount] = value;
        return *this;
    }

    /**
     * @brief Set sfBallotID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setBallotID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfBallotID] = value;
        return *this;
    }

    /**
     * @brief Set sfCouponAccrued (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setCouponAccrued(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfCouponAccrued] = value;
        return *this;
    }

    /**
     * @brief Set sfCouponIndex (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    MPTokenBuilder&
    setCouponIndex(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfCouponIndex] = value;
        return *this;
    }

    /**
     * @brief Build and return the completed MPToken wrapper.
     * @param index The ledger entry index.
     * @return The constructed ledger entry wrapper.
     */
    MPToken
    build(UInt256 const& index)
    {
        return MPToken{std::make_shared<SLE>(std::move(object_), index)};
    }
};

}  // namespace xrpl::ledger_entries
