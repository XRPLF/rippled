// Auto-generated unit tests for transaction ConfidentialMPTHolderKeyUpdate


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/ConfidentialMPTHolderKeyUpdate.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsConfidentialMPTHolderKeyUpdateTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testConfidentialMPTHolderKeyUpdate"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const mPTokenIssuanceIDValue = canonical_UINT192();
    auto const holderEncryptionKeyValue = canonical_VL();
    auto const confidentialBalanceSpendingValue = canonical_VL();
    auto const confidentialBalanceInboxValue = canonical_VL();
    auto const zKProofValue = canonical_VL();

    ConfidentialMPTHolderKeyUpdateBuilder builder{
        accountValue,
        mPTokenIssuanceIDValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setHolderEncryptionKey(holderEncryptionKeyValue);
    builder.setConfidentialBalanceSpending(confidentialBalanceSpendingValue);
    builder.setConfidentialBalanceInbox(confidentialBalanceInboxValue);
    builder.setZKProof(zKProofValue);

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
        auto const& expected = mPTokenIssuanceIDValue;
        auto const actual = tx.getMPTokenIssuanceID();
        expectEqualField(expected, actual, "sfMPTokenIssuanceID");
    }

    // Verify optional fields
    {
        auto const& expected = holderEncryptionKeyValue;
        auto const actualOpt = tx.getHolderEncryptionKey();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfHolderEncryptionKey should be present";
        expectEqualField(expected, *actualOpt, "sfHolderEncryptionKey");
        EXPECT_TRUE(tx.hasHolderEncryptionKey());
    }

    {
        auto const& expected = confidentialBalanceSpendingValue;
        auto const actualOpt = tx.getConfidentialBalanceSpending();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfConfidentialBalanceSpending should be present";
        expectEqualField(expected, *actualOpt, "sfConfidentialBalanceSpending");
        EXPECT_TRUE(tx.hasConfidentialBalanceSpending());
    }

    {
        auto const& expected = confidentialBalanceInboxValue;
        auto const actualOpt = tx.getConfidentialBalanceInbox();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfConfidentialBalanceInbox should be present";
        expectEqualField(expected, *actualOpt, "sfConfidentialBalanceInbox");
        EXPECT_TRUE(tx.hasConfidentialBalanceInbox());
    }

    {
        auto const& expected = zKProofValue;
        auto const actualOpt = tx.getZKProof();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfZKProof should be present";
        expectEqualField(expected, *actualOpt, "sfZKProof");
        EXPECT_TRUE(tx.hasZKProof());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsConfidentialMPTHolderKeyUpdateTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testConfidentialMPTHolderKeyUpdateNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const mPTokenIssuanceIDValue = canonical_UINT192();

    ConfidentialMPTHolderKeyUpdateBuilder builder{
        accountValue,
        mPTokenIssuanceIDValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasHolderEncryptionKey());
    EXPECT_FALSE(tx.getHolderEncryptionKey().has_value());
    EXPECT_FALSE(tx.hasConfidentialBalanceSpending());
    EXPECT_FALSE(tx.getConfidentialBalanceSpending().has_value());
    EXPECT_FALSE(tx.hasConfidentialBalanceInbox());
    EXPECT_FALSE(tx.getConfidentialBalanceInbox().has_value());
    EXPECT_FALSE(tx.hasZKProof());
    EXPECT_FALSE(tx.getZKProof().has_value());
}

}
