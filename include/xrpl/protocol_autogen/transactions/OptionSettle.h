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

class OptionSettleBuilder;

/**
 * @brief Transaction: OptionSettle
 *
 * Type: ttOPTION_SETTLE (252)
 * Delegable: Delegation::Delegable
 * Amendment: featureOptions
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use OptionSettleBuilder to construct new transactions.
 */
class OptionSettle : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttOPTION_SETTLE;

    /**
     * @brief Construct a OptionSettle transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit OptionSettle(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for OptionSettle");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfOptionID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT256::type::value_type
    getOptionID() const
    {
        return this->tx_->at(sfOptionID);
    }

    /**
     * @brief Get sfOptionOfferID (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT256::type::value_type
    getOptionOfferID() const
    {
        return this->tx_->at(sfOptionOfferID);
    }
};

/**
 * @brief Builder for OptionSettle transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class OptionSettleBuilder : public TransactionBuilderBase<OptionSettleBuilder>
{
public:
    /**
     * @brief Construct a new OptionSettleBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param optionID The sfOptionID field value.
     * @param optionOfferID The sfOptionOfferID field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    OptionSettleBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_UINT256::type::value_type> const& optionID,                     std::decay_t<typename SF_UINT256::type::value_type> const& optionOfferID,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<OptionSettleBuilder>(ttOPTION_SETTLE, account, sequence, fee)
    {
        setOptionID(optionID);
        setOptionOfferID(optionOfferID);
    }

    /**
     * @brief Construct a OptionSettleBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    OptionSettleBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttOPTION_SETTLE)
        {
            throw std::runtime_error("Invalid transaction type for OptionSettleBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfOptionID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionSettleBuilder&
    setOptionID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfOptionID] = value;
        return *this;
    }

    /**
     * @brief Set sfOptionOfferID (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    OptionSettleBuilder&
    setOptionOfferID(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfOptionOfferID] = value;
        return *this;
    }

    /**
     * @brief Build and return the OptionSettle wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    OptionSettle
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return OptionSettle{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
