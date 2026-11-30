// Auto-generated unit tests for transaction DepositPreauth


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/DepositPreauth.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsDepositPreauthTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testDepositPreauth"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const authorizeValue = canonical_ACCOUNT();
    auto const unauthorizeValue = canonical_ACCOUNT();
    auto const authorizeCredentialsValue = canonical_ARRAY();
    auto const unauthorizeCredentialsValue = canonical_ARRAY();

    DepositPreauthBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setAuthorize(authorizeValue);
    builder.setUnauthorize(unauthorizeValue);
    builder.setAuthorizeCredentials(authorizeCredentialsValue);
    builder.setUnauthorizeCredentials(unauthorizeCredentialsValue);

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
    // Verify optional fields
    {
        auto const& expected = authorizeValue;
        auto const actualOpt = tx.getAuthorize();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfAuthorize should be present";
        expectEqualField(expected, *actualOpt, "sfAuthorize");
        EXPECT_TRUE(tx.hasAuthorize());
    }

    {
        auto const& expected = unauthorizeValue;
        auto const actualOpt = tx.getUnauthorize();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfUnauthorize should be present";
        expectEqualField(expected, *actualOpt, "sfUnauthorize");
        EXPECT_TRUE(tx.hasUnauthorize());
    }

    {
        auto const& expected = authorizeCredentialsValue;
        auto const actualOpt = tx.getAuthorizeCredentials();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfAuthorizeCredentials should be present";
        expectEqualField(expected, *actualOpt, "sfAuthorizeCredentials");
        EXPECT_TRUE(tx.hasAuthorizeCredentials());
    }

    {
        auto const& expected = unauthorizeCredentialsValue;
        auto const actualOpt = tx.getUnauthorizeCredentials();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfUnauthorizeCredentials should be present";
        expectEqualField(expected, *actualOpt, "sfUnauthorizeCredentials");
        EXPECT_TRUE(tx.hasUnauthorizeCredentials());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsDepositPreauthTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testDepositPreauthNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    DepositPreauthBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasAuthorize());
    EXPECT_FALSE(tx.getAuthorize().has_value());
    EXPECT_FALSE(tx.hasUnauthorize());
    EXPECT_FALSE(tx.getUnauthorize().has_value());
    EXPECT_FALSE(tx.hasAuthorizeCredentials());
    EXPECT_FALSE(tx.getAuthorizeCredentials().has_value());
    EXPECT_FALSE(tx.hasUnauthorizeCredentials());
    EXPECT_FALSE(tx.getUnauthorizeCredentials().has_value());
}

}
