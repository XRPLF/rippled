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

class PublicKeySetBuilder;

/**
 * @brief Transaction: PublicKeySet
 *
 * Type: ttPUBLIC_KEY_SET (96)
 * Delegable: Delegation::NotDelegable
 * Amendment: featureQuantumUOV
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use PublicKeySetBuilder to construct new transactions.
 */
class PublicKeySet : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttPUBLIC_KEY_SET;

    /**
     * @brief Construct a PublicKeySet transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit PublicKeySet(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for PublicKeySet");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfKeyForm (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getKeyForm() const
    {
        if (hasKeyForm())
        {
            return this->tx_->at(sfKeyForm);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfKeyForm is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasKeyForm() const
    {
        return this->tx_->isFieldPresent(sfKeyForm);
    }

    /**
     * @brief Get sfKeyID (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT160::type::value_type>
    getKeyID() const
    {
        if (hasKeyID())
        {
            return this->tx_->at(sfKeyID);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfKeyID is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasKeyID() const
    {
        return this->tx_->isFieldPresent(sfKeyID);
    }

    /**
     * @brief Get sfKeySignature (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getKeySignature() const
    {
        if (hasKeySignature())
        {
            return this->tx_->at(sfKeySignature);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfKeySignature is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasKeySignature() const
    {
        return this->tx_->isFieldPresent(sfKeySignature);
    }
};

/**
 * @brief Builder for PublicKeySet transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class PublicKeySetBuilder : public TransactionBuilderBase<PublicKeySetBuilder>
{
public:
    /**
     * @brief Construct a new PublicKeySetBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    PublicKeySetBuilder(SF_ACCOUNT::type::value_type account,
                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<PublicKeySetBuilder>(ttPUBLIC_KEY_SET, account, sequence, fee)
    {
    }

    /**
     * @brief Construct a PublicKeySetBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    PublicKeySetBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttPUBLIC_KEY_SET)
        {
            throw std::runtime_error("Invalid transaction type for PublicKeySetBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfKeyForm (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    PublicKeySetBuilder&
    setKeyForm(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfKeyForm] = value;
        return *this;
    }

    /**
     * @brief Set sfKeyID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    PublicKeySetBuilder&
    setKeyID(std::decay_t<typename SF_UINT160::type::value_type> const& value)
    {
        object_[sfKeyID] = value;
        return *this;
    }

    /**
     * @brief Set sfKeySignature (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    PublicKeySetBuilder&
    setKeySignature(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfKeySignature] = value;
        return *this;
    }

    /**
     * @brief Build and return the PublicKeySet wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    PublicKeySet
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return PublicKeySet{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
