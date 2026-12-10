// Auto-generated unit tests for ledger entry AccountRoot


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/AccountRoot.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(AccountRootTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const accountValue = canonical_ACCOUNT();
    auto const sequenceValue = canonical_UINT32();
    auto const balanceValue = canonical_AMOUNT();
    auto const ownerCountValue = canonical_UINT32();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const accountTxnIDValue = canonical_UINT256();
    auto const regularKeyValue = canonical_ACCOUNT();
    auto const emailHashValue = canonical_UINT128();
    auto const walletLocatorValue = canonical_UINT256();
    auto const walletSizeValue = canonical_UINT32();
    auto const messageKeyValue = canonical_VL();
    auto const transferRateValue = canonical_UINT32();
    auto const domainValue = canonical_VL();
    auto const tickSizeValue = canonical_UINT8();
    auto const ticketCountValue = canonical_UINT32();
    auto const nFTokenMinterValue = canonical_ACCOUNT();
    auto const mintedNFTokensValue = canonical_UINT32();
    auto const burnedNFTokensValue = canonical_UINT32();
    auto const firstNFTokenSequenceValue = canonical_UINT32();
    auto const sponsoredOwnerCountValue = canonical_UINT32();
    auto const sponsoringOwnerCountValue = canonical_UINT32();
    auto const sponsoringAccountCountValue = canonical_UINT32();
    auto const aMMIDValue = canonical_UINT256();
    auto const vaultIDValue = canonical_UINT256();
    auto const loanBrokerIDValue = canonical_UINT256();

    AccountRootBuilder builder{
        accountValue,
        sequenceValue,
        balanceValue,
        ownerCountValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setAccountTxnID(accountTxnIDValue);
    builder.setRegularKey(regularKeyValue);
    builder.setEmailHash(emailHashValue);
    builder.setWalletLocator(walletLocatorValue);
    builder.setWalletSize(walletSizeValue);
    builder.setMessageKey(messageKeyValue);
    builder.setTransferRate(transferRateValue);
    builder.setDomain(domainValue);
    builder.setTickSize(tickSizeValue);
    builder.setTicketCount(ticketCountValue);
    builder.setNFTokenMinter(nFTokenMinterValue);
    builder.setMintedNFTokens(mintedNFTokensValue);
    builder.setBurnedNFTokens(burnedNFTokensValue);
    builder.setFirstNFTokenSequence(firstNFTokenSequenceValue);
    builder.setSponsoredOwnerCount(sponsoredOwnerCountValue);
    builder.setSponsoringOwnerCount(sponsoringOwnerCountValue);
    builder.setSponsoringAccountCount(sponsoringAccountCountValue);
    builder.setAMMID(aMMIDValue);
    builder.setVaultID(vaultIDValue);
    builder.setLoanBrokerID(loanBrokerIDValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = accountValue;
        auto const actual = entry.getAccount();
        expectEqualField(expected, actual, "sfAccount");
    }

    {
        auto const& expected = sequenceValue;
        auto const actual = entry.getSequence();
        expectEqualField(expected, actual, "sfSequence");
    }

    {
        auto const& expected = balanceValue;
        auto const actual = entry.getBalance();
        expectEqualField(expected, actual, "sfBalance");
    }

    {
        auto const& expected = ownerCountValue;
        auto const actual = entry.getOwnerCount();
        expectEqualField(expected, actual, "sfOwnerCount");
    }

    {
        auto const& expected = previousTxnIDValue;
        auto const actual = entry.getPreviousTxnID();
        expectEqualField(expected, actual, "sfPreviousTxnID");
    }

    {
        auto const& expected = previousTxnLgrSeqValue;
        auto const actual = entry.getPreviousTxnLgrSeq();
        expectEqualField(expected, actual, "sfPreviousTxnLgrSeq");
    }

    {
        auto const& expected = accountTxnIDValue;
        auto const actualOpt = entry.getAccountTxnID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAccountTxnID");
        EXPECT_TRUE(entry.hasAccountTxnID());
    }

    {
        auto const& expected = regularKeyValue;
        auto const actualOpt = entry.getRegularKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRegularKey");
        EXPECT_TRUE(entry.hasRegularKey());
    }

    {
        auto const& expected = emailHashValue;
        auto const actualOpt = entry.getEmailHash();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfEmailHash");
        EXPECT_TRUE(entry.hasEmailHash());
    }

    {
        auto const& expected = walletLocatorValue;
        auto const actualOpt = entry.getWalletLocator();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfWalletLocator");
        EXPECT_TRUE(entry.hasWalletLocator());
    }

    {
        auto const& expected = walletSizeValue;
        auto const actualOpt = entry.getWalletSize();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfWalletSize");
        EXPECT_TRUE(entry.hasWalletSize());
    }

    {
        auto const& expected = messageKeyValue;
        auto const actualOpt = entry.getMessageKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMessageKey");
        EXPECT_TRUE(entry.hasMessageKey());
    }

    {
        auto const& expected = transferRateValue;
        auto const actualOpt = entry.getTransferRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTransferRate");
        EXPECT_TRUE(entry.hasTransferRate());
    }

    {
        auto const& expected = domainValue;
        auto const actualOpt = entry.getDomain();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDomain");
        EXPECT_TRUE(entry.hasDomain());
    }

    {
        auto const& expected = tickSizeValue;
        auto const actualOpt = entry.getTickSize();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTickSize");
        EXPECT_TRUE(entry.hasTickSize());
    }

    {
        auto const& expected = ticketCountValue;
        auto const actualOpt = entry.getTicketCount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTicketCount");
        EXPECT_TRUE(entry.hasTicketCount());
    }

    {
        auto const& expected = nFTokenMinterValue;
        auto const actualOpt = entry.getNFTokenMinter();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfNFTokenMinter");
        EXPECT_TRUE(entry.hasNFTokenMinter());
    }

    {
        auto const& expected = mintedNFTokensValue;
        auto const actualOpt = entry.getMintedNFTokens();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMintedNFTokens");
        EXPECT_TRUE(entry.hasMintedNFTokens());
    }

    {
        auto const& expected = burnedNFTokensValue;
        auto const actualOpt = entry.getBurnedNFTokens();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfBurnedNFTokens");
        EXPECT_TRUE(entry.hasBurnedNFTokens());
    }

    {
        auto const& expected = firstNFTokenSequenceValue;
        auto const actualOpt = entry.getFirstNFTokenSequence();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfFirstNFTokenSequence");
        EXPECT_TRUE(entry.hasFirstNFTokenSequence());
    }

    {
        auto const& expected = sponsoredOwnerCountValue;
        auto const actualOpt = entry.getSponsoredOwnerCount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSponsoredOwnerCount");
        EXPECT_TRUE(entry.hasSponsoredOwnerCount());
    }

    {
        auto const& expected = sponsoringOwnerCountValue;
        auto const actualOpt = entry.getSponsoringOwnerCount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSponsoringOwnerCount");
        EXPECT_TRUE(entry.hasSponsoringOwnerCount());
    }

    {
        auto const& expected = sponsoringAccountCountValue;
        auto const actualOpt = entry.getSponsoringAccountCount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSponsoringAccountCount");
        EXPECT_TRUE(entry.hasSponsoringAccountCount());
    }

    {
        auto const& expected = aMMIDValue;
        auto const actualOpt = entry.getAMMID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAMMID");
        EXPECT_TRUE(entry.hasAMMID());
    }

    {
        auto const& expected = vaultIDValue;
        auto const actualOpt = entry.getVaultID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfVaultID");
        EXPECT_TRUE(entry.hasVaultID());
    }

    {
        auto const& expected = loanBrokerIDValue;
        auto const actualOpt = entry.getLoanBrokerID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLoanBrokerID");
        EXPECT_TRUE(entry.hasLoanBrokerID());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(AccountRootTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const accountValue = canonical_ACCOUNT();
    auto const sequenceValue = canonical_UINT32();
    auto const balanceValue = canonical_AMOUNT();
    auto const ownerCountValue = canonical_UINT32();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    AccountRootBuilder builder{
        accountValue,
        sequenceValue,
        balanceValue,
        ownerCountValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasAccountTxnID());
    EXPECT_FALSE(entry.getAccountTxnID().has_value());
    EXPECT_FALSE(entry.hasRegularKey());
    EXPECT_FALSE(entry.getRegularKey().has_value());
    EXPECT_FALSE(entry.hasEmailHash());
    EXPECT_FALSE(entry.getEmailHash().has_value());
    EXPECT_FALSE(entry.hasWalletLocator());
    EXPECT_FALSE(entry.getWalletLocator().has_value());
    EXPECT_FALSE(entry.hasWalletSize());
    EXPECT_FALSE(entry.getWalletSize().has_value());
    EXPECT_FALSE(entry.hasMessageKey());
    EXPECT_FALSE(entry.getMessageKey().has_value());
    EXPECT_FALSE(entry.hasTransferRate());
    EXPECT_FALSE(entry.getTransferRate().has_value());
    EXPECT_FALSE(entry.hasDomain());
    EXPECT_FALSE(entry.getDomain().has_value());
    EXPECT_FALSE(entry.hasTickSize());
    EXPECT_FALSE(entry.getTickSize().has_value());
    EXPECT_FALSE(entry.hasTicketCount());
    EXPECT_FALSE(entry.getTicketCount().has_value());
    EXPECT_FALSE(entry.hasNFTokenMinter());
    EXPECT_FALSE(entry.getNFTokenMinter().has_value());
    EXPECT_FALSE(entry.hasMintedNFTokens());
    EXPECT_FALSE(entry.getMintedNFTokens().has_value());
    EXPECT_FALSE(entry.hasBurnedNFTokens());
    EXPECT_FALSE(entry.getBurnedNFTokens().has_value());
    EXPECT_FALSE(entry.hasFirstNFTokenSequence());
    EXPECT_FALSE(entry.getFirstNFTokenSequence().has_value());
    EXPECT_FALSE(entry.hasSponsoredOwnerCount());
    EXPECT_FALSE(entry.getSponsoredOwnerCount().has_value());
    EXPECT_FALSE(entry.hasSponsoringOwnerCount());
    EXPECT_FALSE(entry.getSponsoringOwnerCount().has_value());
    EXPECT_FALSE(entry.hasSponsoringAccountCount());
    EXPECT_FALSE(entry.getSponsoringAccountCount().has_value());
    EXPECT_FALSE(entry.hasAMMID());
    EXPECT_FALSE(entry.getAMMID().has_value());
    EXPECT_FALSE(entry.hasVaultID());
    EXPECT_FALSE(entry.getVaultID().has_value());
    EXPECT_FALSE(entry.hasLoanBrokerID());
    EXPECT_FALSE(entry.getLoanBrokerID().has_value());
}
}
