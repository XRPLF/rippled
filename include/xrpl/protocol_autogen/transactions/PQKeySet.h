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

class PQKeySetBuilder;

/**
 * @brief Transaction: PQKeySet
 *
 * Type: ttPQ_KEY_SET (242)
 * Delegable: Delegation::NotDelegable
 * Amendment: featureQuantumUOV
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use PQKeySetBuilder to construct new transactions.
 */
class PQKeySet : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttPQ_KEY_SET;

    /**
     * @brief Construct a PQKeySet transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit PQKeySet(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for PQKeySet");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfPQPublicKey (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getPQPublicKey() const
    {
        if (hasPQPublicKey())
        {
            return this->tx_->at(sfPQPublicKey);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfPQPublicKey is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasPQPublicKey() const
    {
        return this->tx_->isFieldPresent(sfPQPublicKey);
    }

    /**
     * @brief Get sfPQKeyID (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_UINT160::type::value_type>
    getPQKeyID() const
    {
        if (hasPQKeyID())
        {
            return this->tx_->at(sfPQKeyID);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfPQKeyID is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasPQKeyID() const
    {
        return this->tx_->isFieldPresent(sfPQKeyID);
    }

    /**
     * @brief Get sfPQKeySignature (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getPQKeySignature() const
    {
        if (hasPQKeySignature())
        {
            return this->tx_->at(sfPQKeySignature);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfPQKeySignature is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasPQKeySignature() const
    {
        return this->tx_->isFieldPresent(sfPQKeySignature);
    }
};

/**
 * @brief Builder for PQKeySet transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class PQKeySetBuilder : public TransactionBuilderBase<PQKeySetBuilder>
{
public:
    /**
     * @brief Construct a new PQKeySetBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    PQKeySetBuilder(SF_ACCOUNT::type::value_type account,
                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<PQKeySetBuilder>(ttPQ_KEY_SET, account, sequence, fee)
    {
    }

    /**
     * @brief Construct a PQKeySetBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    PQKeySetBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttPQ_KEY_SET)
        {
            throw std::runtime_error("Invalid transaction type for PQKeySetBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfPQPublicKey (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    PQKeySetBuilder&
    setPQPublicKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfPQPublicKey] = value;
        return *this;
    }

    /**
     * @brief Set sfPQKeyID (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    PQKeySetBuilder&
    setPQKeyID(std::decay_t<typename SF_UINT160::type::value_type> const& value)
    {
        object_[sfPQKeyID] = value;
        return *this;
    }

    /**
     * @brief Set sfPQKeySignature (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    PQKeySetBuilder&
    setPQKeySignature(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfPQKeySignature] = value;
        return *this;
    }

    /**
     * @brief Build and return the PQKeySet wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    PQKeySet
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return PQKeySet{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
