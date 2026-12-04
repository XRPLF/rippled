// Auto-generated unit tests for transaction LedgerStateFix


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/LedgerStateFix.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsLedgerStateFixTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testLedgerStateFix"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const ledgerFixTypeValue = canonical_UINT16();
    auto const ownerValue = canonical_ACCOUNT();
    auto const bookDirectoryValue = canonical_UINT256();

    LedgerStateFixBuilder builder{
        accountValue,
        ledgerFixTypeValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setOwner(ownerValue);
    builder.setBookDirectory(bookDirectoryValue);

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
        auto const& expected = ledgerFixTypeValue;
        auto const actual = tx.getLedgerFixType();
        expectEqualField(expected, actual, "sfLedgerFixType");
    }

    // Verify optional fields
    {
        auto const& expected = ownerValue;
        auto const actualOpt = tx.getOwner();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfOwner should be present";
        expectEqualField(expected, *actualOpt, "sfOwner");
        EXPECT_TRUE(tx.hasOwner());
    }

    {
        auto const& expected = bookDirectoryValue;
        auto const actualOpt = tx.getBookDirectory();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBookDirectory should be present";
        expectEqualField(expected, *actualOpt, "sfBookDirectory");
        EXPECT_TRUE(tx.hasBookDirectory());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsLedgerStateFixTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testLedgerStateFixNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const ledgerFixTypeValue = canonical_UINT16();

    LedgerStateFixBuilder builder{
        accountValue,
        ledgerFixTypeValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasOwner());
    EXPECT_FALSE(tx.getOwner().has_value());
    EXPECT_FALSE(tx.hasBookDirectory());
    EXPECT_FALSE(tx.getBookDirectory().has_value());
}

}
