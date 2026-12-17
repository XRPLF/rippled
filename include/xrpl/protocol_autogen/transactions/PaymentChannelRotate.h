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

class PaymentChannelRotateBuilder;

/**
 * @brief Transaction: PaymentChannelRotate
 *
 * Type: ttPAYCHAN_ROTATE (199)
 * Delegable: Delegation::NotDelegable
 * Amendment: featurePaymentChannelRotate
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use PaymentChannelRotateBuilder to construct new transactions.
 */
class PaymentChannelRotate : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttPAYCHAN_ROTATE;

    /**
     * @brief Construct a PaymentChannelRotate transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit PaymentChannelRotate(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for PaymentChannelRotate");
        }
    }

    // Transaction-specific field getters

    /**
     * @brief Get sfChannel (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_UINT256::type::value_type
    getChannel() const
    {
        return this->tx_->at(sfChannel);
    }

    /**
     * @brief Get sfPublicKey (SoeRequired)
     * @return The field value.
     */
    [[nodiscard]]
    SF_VL::type::value_type
    getPublicKey() const
    {
        return this->tx_->at(sfPublicKey);
    }
};

/**
 * @brief Builder for PaymentChannelRotate transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class PaymentChannelRotateBuilder : public TransactionBuilderBase<PaymentChannelRotateBuilder>
{
public:
    /**
     * @brief Construct a new PaymentChannelRotateBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param channel The sfChannel field value.
     * @param publicKey The sfPublicKey field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    PaymentChannelRotateBuilder(SF_ACCOUNT::type::value_type account,
                     std::decay_t<typename SF_UINT256::type::value_type> const& channel,                     std::decay_t<typename SF_VL::type::value_type> const& publicKey,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<PaymentChannelRotateBuilder>(ttPAYCHAN_ROTATE, account, sequence, fee)
    {
        setChannel(channel);
        setPublicKey(publicKey);
    }

    /**
     * @brief Construct a PaymentChannelRotateBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    PaymentChannelRotateBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttPAYCHAN_ROTATE)
        {
            throw std::runtime_error("Invalid transaction type for PaymentChannelRotateBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfChannel (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PaymentChannelRotateBuilder&
    setChannel(std::decay_t<typename SF_UINT256::type::value_type> const& value)
    {
        object_[sfChannel] = value;
        return *this;
    }

    /**
     * @brief Set sfPublicKey (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    PaymentChannelRotateBuilder&
    setPublicKey(std::decay_t<typename SF_VL::type::value_type> const& value)
    {
        object_[sfPublicKey] = value;
        return *this;
    }

    /**
     * @brief Build and return the PaymentChannelRotate wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    PaymentChannelRotate
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return PaymentChannelRotate{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
