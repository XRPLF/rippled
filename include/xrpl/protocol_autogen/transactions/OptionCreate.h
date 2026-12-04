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

class OptionCreateBuilder;

/**
 * @brief Transaction: OptionCreate
 *
 * Type: ttOPTION_CREATE (251)
 * Delegable: Delegation::Delegable
 * Amendment: featureOptions
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use OptionCreateBuilder to construct new transactions.
 */
class OptionCreate : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttOPTION_CREATE;

    /**
     * @brief Construct a OptionCreate transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit OptionCreate(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for OptionCreate");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfStrikePrice (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_AMOUNT::type::value_type
    getStrikePrice() const
    {
        return this->tx_->at(sfStrikePrice);
    }

    /**
     * @brief Get sfAsset (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_ISSUE::type::value_type
    getAsset() const
    {
        return this->tx_->at(sfAsset);
    }

    /**
     * @brief Get sfExpiration (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT32::type::value_type
    getExpiration() const
    {
        return this->tx_->at(sfExpiration);
    }

    /**
     * @brief Get sfPremium (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_AMOUNT::type::value_type
    getPremium() const
    {
        return this->tx_->at(sfPremium);
    }

    /**
     * @brief Get sfQuantity (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT32::type::value_type
    getQuantity() const
    {
        return this->tx_->at(sfQuantity);
    }
};

/**
 * @brief Builder for OptionCreate transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class OptionCreateBuilder : public TransactionBuilderBase<OptionCreateBuilder>
{
public:
    /**
     * @brief Construct a new OptionCreateBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param strikePrice The sfStrikePrice field value.
     * @param asset The sfAsset field value.
     * @param expiration The sfExpiration field value.
     * @param premium The sfPremium field value.
     * @param quantity The sfQuantity field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    OptionCreateBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_AMOUNT::type::value_type> const& strikePrice,                     std::decay_t<typename SF_ISSUE::type::value_type> const& asset,                     std::decay_t<typename SF_UINT32::type::value_type> const& expiration,                     std::decay_t<typename SF_AMOUNT::type::value_type> const& premium,                     std::decay_t<typename SF_UINT32::type::value_type> const& quantity,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<OptionCreateBuilder>(ttOPTION_CREATE, account, sequence, fee)
    {
        setStrikePrice(strikePrice);
        setAsset(asset);
        setExpiration(expiration);
        setPremium(premium);
        setQuantity(quantity);
    }

    /**
     * @brief Construct a OptionCreateBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    OptionCreateBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttOPTION_CREATE)
        {
            throw std::runtime_error("Invalid transaction type for OptionCreateBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfStrikePrice (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionCreateBuilder&
    setStrikePrice(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfStrikePrice] = value;
        return *this;
    }

    /**
     * @brief Set sfAsset (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionCreateBuilder&
    setAsset(std::decay_t<typename SF_ISSUE::type::value_type> const& value)
    {
        object_[sfAsset] = STIssue(sfAsset, value);
        return *this;
    }

    /**
     * @brief Set sfExpiration (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionCreateBuilder&
    setExpiration(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfExpiration] = value;
        return *this;
    }

    /**
     * @brief Set sfPremium (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionCreateBuilder&
    setPremium(std::decay_t<typename SF_AMOUNT::type::value_type> const& value)
    {
        object_[sfPremium] = value;
        return *this;
    }

    /**
     * @brief Set sfQuantity (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionCreateBuilder&
    setQuantity(std::decay_t<typename SF_UINT32::type::value_type> const& value)
    {
        object_[sfQuantity] = value;
        return *this;
    }

    /**
     * @brief Build and return the OptionCreate wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    OptionCreate
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return OptionCreate{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
