// Auto-generated unit tests for transaction Batch


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/Batch.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsBatchTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testBatch"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const rawTransactionsValue = canonical_ARRAY();
    auto const batchSignersValue = canonical_ARRAY();

    BatchBuilder builder{
        accountValue,
        rawTransactionsValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setBatchSigners(batchSignersValue);

    auto tx = builder.build(publicKey, secretKey);

    std::string reason;
    EXPECT_TRUE(tx.validate(reason)) << reason;

    // Verify signing was applied
    EXPECT_FALSE(tx.getSigningPubKey().empty());
    EXPECT_TRUE(tx.hasTxnSignature());

    // Verify common fields
    EXPECT_EQ(tx.getAccount(), accountValue);
    EXPECT_EQ(tx.getSequence(), sequenceValue);
    EXPECT_EQ(tx.getFee(), feeValue);

    // Verify required fields
    {
        auto const& expected = rawTransactionsValue;
        auto const actual = tx.getRawTransactions();
        expectEqualField(expected, actual, "sfRawTransactions");
    }

    // Verify optional fields
    {
        auto const& expected = batchSignersValue;
        auto const actualOpt = tx.getBatchSigners();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBatchSigners should be present";
        expectEqualField(expected, *actualOpt, "sfBatchSigners");
        EXPECT_TRUE(tx.hasBatchSigners());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsBatchTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testBatchNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const rawTransactionsValue = canonical_ARRAY();

    BatchBuilder builder{
        accountValue,
        rawTransactionsValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasBatchSigners());
    EXPECT_FALSE(tx.getBatchSigners().has_value());
}

}
