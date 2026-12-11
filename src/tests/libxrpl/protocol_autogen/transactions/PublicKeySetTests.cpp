// Auto-generated unit tests for transaction PublicKeySet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/PublicKeySet.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>

#include <string>

namespace xrpl::transactions {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed.
TEST(TransactionsPublicKeySetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testPublicKeySet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const keyFormValue = canonical_VL();
    auto const keyIDValue = canonical_UINT160();
    auto const keySignatureValue = canonical_VL();

    PublicKeySetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setKeyForm(keyFormValue);
    builder.setKeyID(keyIDValue);
    builder.setKeySignature(keySignatureValue);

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
        auto const& expected = keyFormValue;
        auto const actualOpt = tx.getKeyForm();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfKeyForm should be present";
        expectEqualField(expected, *actualOpt, "sfKeyForm");
        EXPECT_TRUE(tx.hasKeyForm());
    }

    {
        auto const& expected = keyIDValue;
        auto const actualOpt = tx.getKeyID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfKeyID should be present";
        expectEqualField(expected, *actualOpt, "sfKeyID");
        EXPECT_TRUE(tx.hasKeyID());
    }

    {
        auto const& expected = keySignatureValue;
        auto const actualOpt = tx.getKeySignature();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfKeySignature should be present";
        expectEqualField(expected, *actualOpt, "sfKeySignature");
        EXPECT_TRUE(tx.hasKeySignature());
    }

}

// 2 & 4) Start from an STTx, construct a builder from it, build a new wrapper,
// and verify all fields match.
TEST(TransactionsPublicKeySetTests, BuilderFromStTxRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testPublicKeySetFromTx"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 2;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const keyFormValue = canonical_VL();
    auto const keyIDValue = canonical_UINT160();
    auto const keySignatureValue = canonical_VL();

    // Build an initial transaction
    PublicKeySetBuilder initialBuilder{
        accountValue,
        sequenceValue,
        feeValue
    };

    initialBuilder.setKeyForm(keyFormValue);
    initialBuilder.setKeyID(keyIDValue);
    initialBuilder.setKeySignature(keySignatureValue);

    auto initialTx = initialBuilder.build(publicKey, secretKey);

    // Create builder from existing STTx
    PublicKeySetBuilder builderFromTx{initialTx.getSTTx()};

    auto rebuiltTx = builderFromTx.build(publicKey, secretKey);

    std::string reason;
    EXPECT_TRUE(rebuiltTx.validate(reason)) << reason;

    // Verify common fields
    EXPECT_EQ(rebuiltTx.getAccount(), accountValue);
    EXPECT_EQ(rebuiltTx.getSequence(), sequenceValue);
    EXPECT_EQ(rebuiltTx.getFee(), feeValue);

    // Verify required fields
    // Verify optional fields
    {
        auto const& expected = keyFormValue;
        auto const actualOpt = rebuiltTx.getKeyForm();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfKeyForm should be present";
        expectEqualField(expected, *actualOpt, "sfKeyForm");
    }

    {
        auto const& expected = keyIDValue;
        auto const actualOpt = rebuiltTx.getKeyID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfKeyID should be present";
        expectEqualField(expected, *actualOpt, "sfKeyID");
    }

    {
        auto const& expected = keySignatureValue;
        auto const actualOpt = rebuiltTx.getKeySignature();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfKeySignature should be present";
        expectEqualField(expected, *actualOpt, "sfKeySignature");
    }

}

// 3) Verify wrapper throws when constructed from wrong transaction type.
TEST(TransactionsPublicKeySetTests, WrapperThrowsOnWrongTxType)
{
    // Build a valid transaction of a different type
    auto const [pk, sk] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testWrongType"));
    auto const account = calcAccountID(pk);

    AccountSetBuilder wrongBuilder{account, 1, canonical_AMOUNT()};
    auto wrongTx = wrongBuilder.build(pk, sk);

    EXPECT_THROW(PublicKeySet{wrongTx.getSTTx()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong transaction type.
TEST(TransactionsPublicKeySetTests, BuilderThrowsOnWrongTxType)
{
    // Build a valid transaction of a different type
    auto const [pk, sk] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testWrongTypeBuilder"));
    auto const account = calcAccountID(pk);

    AccountSetBuilder wrongBuilder{account, 1, canonical_AMOUNT()};
    auto wrongTx = wrongBuilder.build(pk, sk);

    EXPECT_THROW(PublicKeySetBuilder{wrongTx.getSTTx()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsPublicKeySetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testPublicKeySetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    PublicKeySetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasKeyForm());
    EXPECT_FALSE(tx.getKeyForm().has_value());
    EXPECT_FALSE(tx.hasKeyID());
    EXPECT_FALSE(tx.getKeyID().has_value());
    EXPECT_FALSE(tx.hasKeySignature());
    EXPECT_FALSE(tx.getKeySignature().has_value());
}

}
