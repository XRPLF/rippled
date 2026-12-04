// Auto-generated unit tests for transaction SignerListSet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/SignerListSet.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsSignerListSetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSignerListSet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const signerQuorumValue = canonical_UINT32();
    auto const signerEntriesValue = canonical_ARRAY();

    SignerListSetBuilder builder{
        accountValue,
        signerQuorumValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setSignerEntries(signerEntriesValue);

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
        auto const& expected = signerQuorumValue;
        auto const actual = tx.getSignerQuorum();
        expectEqualField(expected, actual, "sfSignerQuorum");
    }

    // Verify optional fields
    {
        auto const& expected = signerEntriesValue;
        auto const actualOpt = tx.getSignerEntries();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfSignerEntries should be present";
        expectEqualField(expected, *actualOpt, "sfSignerEntries");
        EXPECT_TRUE(tx.hasSignerEntries());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsSignerListSetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSignerListSetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const signerQuorumValue = canonical_UINT32();

    SignerListSetBuilder builder{
        accountValue,
        signerQuorumValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasSignerEntries());
    EXPECT_FALSE(tx.getSignerEntries().has_value());
}

}
