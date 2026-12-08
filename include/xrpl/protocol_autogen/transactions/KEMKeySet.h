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

class KEMKeySetBuilder;

/**
 * @brief Transaction: KEMKeySet
 *
 * Type: ttKEM_KEY_SET (254)
 * Delegable: Delegation::NotDelegable
 * Amendment: featureQuantumKEM
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use KEMKeySetBuilder to construct new transactions.
 */
class KEMKeySet : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttKEM_KEY_SET;

    /**
     * @brief Construct a KEMKeySet transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit KEMKeySet(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for KEMKeySet");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfKEMPublicKey (SoeOptional)
     * @return The field value, or std::nullopt if not present.
     */
    [[nodiscard]]
    protocol_autogen::Optional<SF_VL::type::value_type>
    getKEMPublicKey() const
    {
        if (hasKEMPublicKey())
        {
            return this->tx_->at(sfKEMPublicKey);
        }
        return std::nullopt;
    }

    /**
     * @brief Check if sfKEMPublicKey is present.
     * @return True if the field is present, false otherwise.
     */
    [[nodiscard]]
    bool
    hasKEMPublicKey() const
    {
        return this->tx_->isFieldPresent(sfKEMPublicKey);
    }
};

/**
 * @brief Builder for KEMKeySet transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class KEMKeySetBuilder : public TransactionBuilderBase<KEMKeySetBuilder>
{
public:
    /**
     * @brief Construct a new KEMKeySetBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    KEMKeySetBuilder(SF_ACCOUNT::type::value_type account,
                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<KEMKeySetBuilder>(ttKEM_KEY_SET, account, sequence, fee)
    {
    }

    /**
     * @brief Construct a KEMKeySetBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    KEMKeySetBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttKEM_KEY_SET)
        {
            throw std::runtime_error("Invalid transaction type for KEMKeySetBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfKEMPublicKey (SoeOptional)
     * @return Reference to this builder for method chaining.
     */
    KEMKeySetBuilder&
    setKEMPublicKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfKEMPublicKey] = value;
        return *this;
    }

    /**
     * @brief Build and return the KEMKeySet wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    KEMKeySet
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return KEMKeySet{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
