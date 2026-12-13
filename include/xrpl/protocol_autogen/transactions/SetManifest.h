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

class SetManifestBuilder;

/**
 * @brief Transaction: SetManifest
 *
 * Type: ttMANIFEST_SET (253)
 * Delegable: Delegation::NotDelegable
 * Amendment: featureOnChainManifests
 * Privileges: Privilege::NoPriv
 *
 * Immutable wrapper around STTx providing type-safe field access.
 * Use SetManifestBuilder to construct new transactions.
 */
class SetManifest : public TransactionBase
{
public:
    static constexpr xrpl::TxType txType = ttMANIFEST_SET;

    /**
     * @brief Construct a SetManifest transaction wrapper from an existing STTx object.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    explicit SetManifest(std::shared_ptr<STTx const> tx)
        : TransactionBase(std::move(tx))
    {
        // Verify transaction type
        if (tx_->getTxnType() != txType)
        {
            throw std::runtime_error("Invalid transaction type for SetManifest");
        }
    }

    // Transaction-specific field getters
    /**
     * @brief Get sfManifest (SoeRequired)
     * @note This is an untyped field.
     * @return The field value.
     */
    [[nodiscard]]
    STObject
    getManifest() const
    {
        return this->tx_->getFieldObject(sfManifest);
    }
};

/**
 * @brief Builder for SetManifest transactions.
 *
 * Provides a fluent interface for constructing transactions with method chaining.
 * Uses STObject internally for flexible transaction construction.
 * Inherits common field setters from TransactionBuilderBase.
 */
class SetManifestBuilder : public TransactionBuilderBase<SetManifestBuilder>
{
public:
    /**
     * @brief Construct a new SetManifestBuilder with required fields.
     * @param account The account initiating the transaction.
     * @param manifest The sfManifest field value.
     * @param sequence Optional sequence number for the transaction.
     * @param fee Optional fee for the transaction.
     */
    SetManifestBuilder(SF_ACCOUNT::type::value_type account,
                     STObject const& manifest,                    std::optional<SF_UINT32::type::value_type> sequence = std::nullopt,
                    std::optional<SF_AMOUNT::type::value_type> fee = std::nullopt
)
        : TransactionBuilderBase<SetManifestBuilder>(ttMANIFEST_SET, account, sequence, fee)
    {
        setManifest(manifest);
    }

    /**
     * @brief Construct a SetManifestBuilder from an existing STTx object.
     * @param tx The existing transaction to copy from.
     * @throws std::runtime_error if the transaction type doesn't match.
     */
    SetManifestBuilder(std::shared_ptr<STTx const> tx)
    {
        if (tx->getTxnType() != ttMANIFEST_SET)
        {
            throw std::runtime_error("Invalid transaction type for SetManifestBuilder");
        }
        object_ = *tx;
    }

    /**
     * @brief Transaction-specific field setters
     */

    /**
     * @brief Set sfManifest (SoeRequired)
     * @return Reference to this builder for method chaining.
     */
    SetManifestBuilder&
    setManifest(STObject const& value)
    {
        object_.setFieldObject(sfManifest, value);
        return *this;
    }

    /**
     * @brief Build and return the SetManifest wrapper.
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @return The constructed transaction wrapper.
     */
    SetManifest
    build(PublicKey const& publicKey, SecretKey const& secretKey)
    {
        sign(publicKey, secretKey);
        return SetManifest{std::make_shared<STTx>(std::move(object_))};
    }
};

}  // namespace xrpl::transactions
