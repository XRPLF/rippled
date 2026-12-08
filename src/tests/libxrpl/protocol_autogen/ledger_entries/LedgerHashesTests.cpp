// Auto-generated unit tests for ledger entry LedgerHashes


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/LedgerHashes.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(LedgerHashesTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const firstLedgerSequenceValue = canonical_UINT32();
    auto const lastLedgerSequenceValue = canonical_UINT32();
    auto const hashesValue = canonical_VECTOR256();

    LedgerHashesBuilder builder{
        hashesValue
    };

    builder.setFirstLedgerSequence(firstLedgerSequenceValue);
    builder.setLastLedgerSequence(lastLedgerSequenceValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = hashesValue;
        auto const actual = entry.getHashes();
        expectEqualField(expected, actual, "sfHashes");
    }

    {
        auto const& expected = firstLedgerSequenceValue;
        auto const actualOpt = entry.getFirstLedgerSequence();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfFirstLedgerSequence");
        EXPECT_TRUE(entry.hasFirstLedgerSequence());
    }

    {
        auto const& expected = lastLedgerSequenceValue;
        auto const actualOpt = entry.getLastLedgerSequence();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLastLedgerSequence");
        EXPECT_TRUE(entry.hasLastLedgerSequence());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(LedgerHashesTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const hashesValue = canonical_VECTOR256();

    LedgerHashesBuilder builder{
        hashesValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasFirstLedgerSequence());
    EXPECT_FALSE(entry.getFirstLedgerSequence().has_value());
    EXPECT_FALSE(entry.hasLastLedgerSequence());
    EXPECT_FALSE(entry.getLastLedgerSequence().has_value());
}
}
