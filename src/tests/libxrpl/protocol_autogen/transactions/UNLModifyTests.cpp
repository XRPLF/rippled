// Auto-generated unit tests for transaction UNLModify


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/UNLModify.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsUNLModifyTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testUNLModify"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const uNLModifyDisablingValue = canonical_UINT8();
    auto const ledgerSequenceValue = canonical_UINT32();
    auto const uNLModifyValidatorValue = canonical_VL();

    UNLModifyBuilder builder{
        accountValue,
        uNLModifyDisablingValue,
        ledgerSequenceValue,
        uNLModifyValidatorValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields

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
        auto const& expected = uNLModifyDisablingValue;
        auto const actual = tx.getUNLModifyDisabling();
        expectEqualField(expected, actual, "sfUNLModifyDisabling");
    }

    {
        auto const& expected = ledgerSequenceValue;
        auto const actual = tx.getLedgerSequence();
        expectEqualField(expected, actual, "sfLedgerSequence");
    }

    {
        auto const& expected = uNLModifyValidatorValue;
        auto const actual = tx.getUNLModifyValidator();
        expectEqualField(expected, actual, "sfUNLModifyValidator");
    }

    // Verify optional fields
}


}
