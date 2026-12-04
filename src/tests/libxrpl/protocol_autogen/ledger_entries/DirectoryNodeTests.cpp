// Auto-generated unit tests for ledger entry DirectoryNode


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/DirectoryNode.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(DirectoryNodeTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const takerPaysCurrencyValue = canonical_UINT160();
    auto const takerPaysIssuerValue = canonical_UINT160();
    auto const takerPaysMPTValue = canonical_UINT192();
    auto const takerGetsCurrencyValue = canonical_UINT160();
    auto const takerGetsIssuerValue = canonical_UINT160();
    auto const takerGetsMPTValue = canonical_UINT192();
    auto const exchangeRateValue = canonical_UINT64();
    auto const indexesValue = canonical_VECTOR256();
    auto const rootIndexValue = canonical_UINT256();
    auto const indexNextValue = canonical_UINT64();
    auto const indexPreviousValue = canonical_UINT64();
    auto const nFTokenIDValue = canonical_UINT256();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const domainIDValue = canonical_UINT256();

    DirectoryNodeBuilder builder{
        indexesValue,
        rootIndexValue
    };

    builder.setOwner(ownerValue);
    builder.setTakerPaysCurrency(takerPaysCurrencyValue);
    builder.setTakerPaysIssuer(takerPaysIssuerValue);
    builder.setTakerPaysMPT(takerPaysMPTValue);
    builder.setTakerGetsCurrency(takerGetsCurrencyValue);
    builder.setTakerGetsIssuer(takerGetsIssuerValue);
    builder.setTakerGetsMPT(takerGetsMPTValue);
    builder.setExchangeRate(exchangeRateValue);
    builder.setIndexNext(indexNextValue);
    builder.setIndexPrevious(indexPreviousValue);
    builder.setNFTokenID(nFTokenIDValue);
    builder.setPreviousTxnID(previousTxnIDValue);
    builder.setPreviousTxnLgrSeq(previousTxnLgrSeqValue);
    builder.setDomainID(domainIDValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = indexesValue;
        auto const actual = entry.getIndexes();
        expectEqualField(expected, actual, "sfIndexes");
    }

    {
        auto const& expected = rootIndexValue;
        auto const actual = entry.getRootIndex();
        expectEqualField(expected, actual, "sfRootIndex");
    }

    {
        auto const& expected = ownerValue;
        auto const actualOpt = entry.getOwner();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfOwner");
        EXPECT_TRUE(entry.hasOwner());
    }

    {
        auto const& expected = takerPaysCurrencyValue;
        auto const actualOpt = entry.getTakerPaysCurrency();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTakerPaysCurrency");
        EXPECT_TRUE(entry.hasTakerPaysCurrency());
    }

    {
        auto const& expected = takerPaysIssuerValue;
        auto const actualOpt = entry.getTakerPaysIssuer();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTakerPaysIssuer");
        EXPECT_TRUE(entry.hasTakerPaysIssuer());
    }

    {
        auto const& expected = takerPaysMPTValue;
        auto const actualOpt = entry.getTakerPaysMPT();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTakerPaysMPT");
        EXPECT_TRUE(entry.hasTakerPaysMPT());
    }

    {
        auto const& expected = takerGetsCurrencyValue;
        auto const actualOpt = entry.getTakerGetsCurrency();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTakerGetsCurrency");
        EXPECT_TRUE(entry.hasTakerGetsCurrency());
    }

    {
        auto const& expected = takerGetsIssuerValue;
        auto const actualOpt = entry.getTakerGetsIssuer();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTakerGetsIssuer");
        EXPECT_TRUE(entry.hasTakerGetsIssuer());
    }

    {
        auto const& expected = takerGetsMPTValue;
        auto const actualOpt = entry.getTakerGetsMPT();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTakerGetsMPT");
        EXPECT_TRUE(entry.hasTakerGetsMPT());
    }

    {
        auto const& expected = exchangeRateValue;
        auto const actualOpt = entry.getExchangeRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfExchangeRate");
        EXPECT_TRUE(entry.hasExchangeRate());
    }

    {
        auto const& expected = indexNextValue;
        auto const actualOpt = entry.getIndexNext();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIndexNext");
        EXPECT_TRUE(entry.hasIndexNext());
    }

    {
        auto const& expected = indexPreviousValue;
        auto const actualOpt = entry.getIndexPrevious();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIndexPrevious");
        EXPECT_TRUE(entry.hasIndexPrevious());
    }

    {
        auto const& expected = nFTokenIDValue;
        auto const actualOpt = entry.getNFTokenID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfNFTokenID");
        EXPECT_TRUE(entry.hasNFTokenID());
    }

    {
        auto const& expected = previousTxnIDValue;
        auto const actualOpt = entry.getPreviousTxnID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousTxnID");
        EXPECT_TRUE(entry.hasPreviousTxnID());
    }

    {
        auto const& expected = previousTxnLgrSeqValue;
        auto const actualOpt = entry.getPreviousTxnLgrSeq();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousTxnLgrSeq");
        EXPECT_TRUE(entry.hasPreviousTxnLgrSeq());
    }

    {
        auto const& expected = domainIDValue;
        auto const actualOpt = entry.getDomainID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDomainID");
        EXPECT_TRUE(entry.hasDomainID());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(DirectoryNodeTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const indexesValue = canonical_VECTOR256();
    auto const rootIndexValue = canonical_UINT256();

    DirectoryNodeBuilder builder{
        indexesValue,
        rootIndexValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasOwner());
    EXPECT_FALSE(entry.getOwner().has_value());
    EXPECT_FALSE(entry.hasTakerPaysCurrency());
    EXPECT_FALSE(entry.getTakerPaysCurrency().has_value());
    EXPECT_FALSE(entry.hasTakerPaysIssuer());
    EXPECT_FALSE(entry.getTakerPaysIssuer().has_value());
    EXPECT_FALSE(entry.hasTakerPaysMPT());
    EXPECT_FALSE(entry.getTakerPaysMPT().has_value());
    EXPECT_FALSE(entry.hasTakerGetsCurrency());
    EXPECT_FALSE(entry.getTakerGetsCurrency().has_value());
    EXPECT_FALSE(entry.hasTakerGetsIssuer());
    EXPECT_FALSE(entry.getTakerGetsIssuer().has_value());
    EXPECT_FALSE(entry.hasTakerGetsMPT());
    EXPECT_FALSE(entry.getTakerGetsMPT().has_value());
    EXPECT_FALSE(entry.hasExchangeRate());
    EXPECT_FALSE(entry.getExchangeRate().has_value());
    EXPECT_FALSE(entry.hasIndexNext());
    EXPECT_FALSE(entry.getIndexNext().has_value());
    EXPECT_FALSE(entry.hasIndexPrevious());
    EXPECT_FALSE(entry.getIndexPrevious().has_value());
    EXPECT_FALSE(entry.hasNFTokenID());
    EXPECT_FALSE(entry.getNFTokenID().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnID());
    EXPECT_FALSE(entry.getPreviousTxnID().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnLgrSeq());
    EXPECT_FALSE(entry.getPreviousTxnLgrSeq().has_value());
    EXPECT_FALSE(entry.hasDomainID());
    EXPECT_FALSE(entry.getDomainID().has_value());
}
}
