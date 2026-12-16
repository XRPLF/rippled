// Auto-generated unit tests for transaction PQKeySet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/PQKeySet.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>

#include <string>

namespace xrpl::transactions {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed.
TEST(TransactionsPQKeySetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testPQKeySet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const pQPublicKeyValue = canonical_VL();
    auto const pQKeyIDValue = canonical_UINT160();
    auto const pQKeySignatureValue = canonical_VL();

    PQKeySetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setPQPublicKey(pQPublicKeyValue);
    builder.setPQKeyID(pQKeyIDValue);
    builder.setPQKeySignature(pQKeySignatureValue);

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
        auto const& expected = pQPublicKeyValue;
        auto const actualOpt = tx.getPQPublicKey();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPQPublicKey should be present";
        expectEqualField(expected, *actualOpt, "sfPQPublicKey");
        EXPECT_TRUE(tx.hasPQPublicKey());
    }

    {
        auto const& expected = pQKeyIDValue;
        auto const actualOpt = tx.getPQKeyID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPQKeyID should be present";
        expectEqualField(expected, *actualOpt, "sfPQKeyID");
        EXPECT_TRUE(tx.hasPQKeyID());
    }

    {
        auto const& expected = pQKeySignatureValue;
        auto const actualOpt = tx.getPQKeySignature();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPQKeySignature should be present";
        expectEqualField(expected, *actualOpt, "sfPQKeySignature");
        EXPECT_TRUE(tx.hasPQKeySignature());
    }

}

// 2 & 4) Start from an STTx, construct a builder from it, build a new wrapper,
// and verify all fields match.
TEST(TransactionsPQKeySetTests, BuilderFromStTxRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testPQKeySetFromTx"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 2;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const pQPublicKeyValue = canonical_VL();
    auto const pQKeyIDValue = canonical_UINT160();
    auto const pQKeySignatureValue = canonical_VL();

    // Build an initial transaction
    PQKeySetBuilder initialBuilder{
        accountValue,
        sequenceValue,
        feeValue
    };

    initialBuilder.setPQPublicKey(pQPublicKeyValue);
    initialBuilder.setPQKeyID(pQKeyIDValue);
    initialBuilder.setPQKeySignature(pQKeySignatureValue);

    auto initialTx = initialBuilder.build(publicKey, secretKey);

    // Create builder from existing STTx
    PQKeySetBuilder builderFromTx{initialTx.getSTTx()};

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
        auto const& expected = pQPublicKeyValue;
        auto const actualOpt = rebuiltTx.getPQPublicKey();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPQPublicKey should be present";
        expectEqualField(expected, *actualOpt, "sfPQPublicKey");
    }

    {
        auto const& expected = pQKeyIDValue;
        auto const actualOpt = rebuiltTx.getPQKeyID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPQKeyID should be present";
        expectEqualField(expected, *actualOpt, "sfPQKeyID");
    }

    {
        auto const& expected = pQKeySignatureValue;
        auto const actualOpt = rebuiltTx.getPQKeySignature();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPQKeySignature should be present";
        expectEqualField(expected, *actualOpt, "sfPQKeySignature");
    }

}

// 3) Verify wrapper throws when constructed from wrong transaction type.
TEST(TransactionsPQKeySetTests, WrapperThrowsOnWrongTxType)
{
    // Build a valid transaction of a different type
    auto const [pk, sk] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testWrongType"));
    auto const account = calcAccountID(pk);

    AccountSetBuilder wrongBuilder{account, 1, canonical_AMOUNT()};
    auto wrongTx = wrongBuilder.build(pk, sk);

    EXPECT_THROW(PQKeySet{wrongTx.getSTTx()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong transaction type.
TEST(TransactionsPQKeySetTests, BuilderThrowsOnWrongTxType)
{
    // Build a valid transaction of a different type
    auto const [pk, sk] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testWrongTypeBuilder"));
    auto const account = calcAccountID(pk);

    AccountSetBuilder wrongBuilder{account, 1, canonical_AMOUNT()};
    auto wrongTx = wrongBuilder.build(pk, sk);

    EXPECT_THROW(PQKeySetBuilder{wrongTx.getSTTx()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsPQKeySetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testPQKeySetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    PQKeySetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasPQPublicKey());
    EXPECT_FALSE(tx.getPQPublicKey().has_value());
    EXPECT_FALSE(tx.hasPQKeyID());
    EXPECT_FALSE(tx.getPQKeyID().has_value());
    EXPECT_FALSE(tx.hasPQKeySignature());
    EXPECT_FALSE(tx.getPQKeySignature().has_value());
}

}
