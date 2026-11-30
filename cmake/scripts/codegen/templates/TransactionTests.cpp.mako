// Auto-generated unit tests for transaction ${name}
<%
    required_fields = [f for f in fields if f["requirement"] == "SoeRequired"]
    optional_fields = [f for f in fields if f["requirement"] != "SoeRequired"]

    def canonical_expr(field):
        return f"canonical_{field['stiSuffix']}()"
%>

#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/${name}.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(Transactions${name}Tests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("test${name}"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
% for field in fields:
    auto const ${field["paramName"]}Value = ${canonical_expr(field)};
% endfor

    ${name}Builder builder{
        accountValue,
% for field in required_fields:
        ${field["paramName"]}Value,
% endfor
        sequenceValue,
        feeValue
    };

    // Set optional fields
% for field in optional_fields:
    builder.set${field["name"][2:]}(${field["paramName"]}Value);
% endfor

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
% for field in required_fields:
    {
        auto const& expected = ${field["paramName"]}Value;
        auto const actual = tx.get${field["name"][2:]}();
        expectEqualField(expected, actual, "${field["name"]}");
    }

% endfor
    // Verify optional fields
% for field in optional_fields:
    {
        auto const& expected = ${field["paramName"]}Value;
        auto const actualOpt = tx.get${field["name"][2:]}();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field ${field["name"]} should be present";
        expectEqualField(expected, *actualOpt, "${field["name"]}");
        EXPECT_TRUE(tx.has${field["name"][2:]}());
    }

% endfor
}

% if optional_fields:
// Build with only required fields and verify optional fields return nullopt.
TEST(Transactions${name}Tests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("test${name}Nullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
% for field in required_fields:
    auto const ${field["paramName"]}Value = ${canonical_expr(field)};
% endfor

    ${name}Builder builder{
        accountValue,
% for field in required_fields:
        ${field["paramName"]}Value,
% endfor
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
% for field in optional_fields:
    EXPECT_FALSE(tx.has${field["name"][2:]}());
    EXPECT_FALSE(tx.get${field["name"][2:]}().has_value());
% endfor
}
% endif

}
