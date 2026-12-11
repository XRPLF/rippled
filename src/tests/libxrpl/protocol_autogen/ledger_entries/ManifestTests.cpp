// Auto-generated unit tests for ledger entry Manifest


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/Manifest.h>
#include <xrpl/protocol_autogen/ledger_entries/Ticket.h>

#include <string>

namespace xrpl::ledger_entries {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed for both the
// builder's STObject and the wrapper's SLE.
TEST(ManifestTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const accountValue = canonical_ACCOUNT();
    auto const publicKeyValue = canonical_VL();
    auto const signingPubKeyValue = canonical_VL();
    auto const masterKeyFormValue = canonical_VL();
    auto const signingKeyFormValue = canonical_VL();
    auto const sequenceValue = canonical_UINT32();
    auto const domainValue = canonical_VL();
    auto const masterSignatureValue = canonical_VL();
    auto const signatureValue = canonical_VL();
    auto const manifestIDValue = canonical_UINT256();
    auto const ownerNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    ManifestBuilder builder{
        accountValue,
        publicKeyValue,
        sequenceValue,
        masterSignatureValue,
        ownerNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setSigningPubKey(signingPubKeyValue);
    builder.setMasterKeyForm(masterKeyFormValue);
    builder.setSigningKeyForm(signingKeyFormValue);
    builder.setDomain(domainValue);
    builder.setSignature(signatureValue);
    builder.setManifestID(manifestIDValue);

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
        auto const& expected = publicKeyValue;
        auto const actual = entry.getPublicKey();
        expectEqualField(expected, actual, "sfPublicKey");
    }

    {
        auto const& expected = sequenceValue;
        auto const actual = entry.getSequence();
        expectEqualField(expected, actual, "sfSequence");
    }

    {
        auto const& expected = masterSignatureValue;
        auto const actual = entry.getMasterSignature();
        expectEqualField(expected, actual, "sfMasterSignature");
    }

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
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
        auto const& expected = signingPubKeyValue;
        auto const actualOpt = entry.getSigningPubKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSigningPubKey");
        EXPECT_TRUE(entry.hasSigningPubKey());
    }

    {
        auto const& expected = masterKeyFormValue;
        auto const actualOpt = entry.getMasterKeyForm();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMasterKeyForm");
        EXPECT_TRUE(entry.hasMasterKeyForm());
    }

    {
        auto const& expected = signingKeyFormValue;
        auto const actualOpt = entry.getSigningKeyForm();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSigningKeyForm");
        EXPECT_TRUE(entry.hasSigningKeyForm());
    }

    {
        auto const& expected = domainValue;
        auto const actualOpt = entry.getDomain();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDomain");
        EXPECT_TRUE(entry.hasDomain());
    }

    {
        auto const& expected = signatureValue;
        auto const actualOpt = entry.getSignature();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSignature");
        EXPECT_TRUE(entry.hasSignature());
    }

    {
        auto const& expected = manifestIDValue;
        auto const actualOpt = entry.getManifestID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfManifestID");
        EXPECT_TRUE(entry.hasManifestID());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// 2 & 4) Start from an SLE, set fields directly on it, construct a builder
// from that SLE, build a new wrapper, and verify all fields (and validate()).
TEST(ManifestTests, BuilderFromSleRoundTrip)
{
    UInt256 const index{2u};

    auto const accountValue = canonical_ACCOUNT();
    auto const publicKeyValue = canonical_VL();
    auto const signingPubKeyValue = canonical_VL();
    auto const masterKeyFormValue = canonical_VL();
    auto const signingKeyFormValue = canonical_VL();
    auto const sequenceValue = canonical_UINT32();
    auto const domainValue = canonical_VL();
    auto const masterSignatureValue = canonical_VL();
    auto const signatureValue = canonical_VL();
    auto const manifestIDValue = canonical_UINT256();
    auto const ownerNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    auto sle = std::make_shared<SLE>(Manifest::entryType, index);

    sle->at(sfAccount) = accountValue;
    sle->at(sfPublicKey) = publicKeyValue;
    sle->at(sfSigningPubKey) = signingPubKeyValue;
    sle->at(sfMasterKeyForm) = masterKeyFormValue;
    sle->at(sfSigningKeyForm) = signingKeyFormValue;
    sle->at(sfSequence) = sequenceValue;
    sle->at(sfDomain) = domainValue;
    sle->at(sfMasterSignature) = masterSignatureValue;
    sle->at(sfSignature) = signatureValue;
    sle->at(sfManifestID) = manifestIDValue;
    sle->at(sfOwnerNode) = ownerNodeValue;
    sle->at(sfPreviousTxnID) = previousTxnIDValue;
    sle->at(sfPreviousTxnLgrSeq) = previousTxnLgrSeqValue;

    ManifestBuilder builderFromSle{sle};
    EXPECT_TRUE(builderFromSle.validate());

    auto const entryFromBuilder = builderFromSle.build(index);

    Manifest entryFromSle{sle};
    EXPECT_TRUE(entryFromBuilder.validate());
    EXPECT_TRUE(entryFromSle.validate());

    {
        auto const& expected = accountValue;

        auto const fromSle = entryFromSle.getAccount();
        auto const fromBuilder = entryFromBuilder.getAccount();

        expectEqualField(expected, fromSle, "sfAccount");
        expectEqualField(expected, fromBuilder, "sfAccount");
    }

    {
        auto const& expected = publicKeyValue;

        auto const fromSle = entryFromSle.getPublicKey();
        auto const fromBuilder = entryFromBuilder.getPublicKey();

        expectEqualField(expected, fromSle, "sfPublicKey");
        expectEqualField(expected, fromBuilder, "sfPublicKey");
    }

    {
        auto const& expected = sequenceValue;

        auto const fromSle = entryFromSle.getSequence();
        auto const fromBuilder = entryFromBuilder.getSequence();

        expectEqualField(expected, fromSle, "sfSequence");
        expectEqualField(expected, fromBuilder, "sfSequence");
    }

    {
        auto const& expected = masterSignatureValue;

        auto const fromSle = entryFromSle.getMasterSignature();
        auto const fromBuilder = entryFromBuilder.getMasterSignature();

        expectEqualField(expected, fromSle, "sfMasterSignature");
        expectEqualField(expected, fromBuilder, "sfMasterSignature");
    }

    {
        auto const& expected = ownerNodeValue;

        auto const fromSle = entryFromSle.getOwnerNode();
        auto const fromBuilder = entryFromBuilder.getOwnerNode();

        expectEqualField(expected, fromSle, "sfOwnerNode");
        expectEqualField(expected, fromBuilder, "sfOwnerNode");
    }

    {
        auto const& expected = previousTxnIDValue;

        auto const fromSle = entryFromSle.getPreviousTxnID();
        auto const fromBuilder = entryFromBuilder.getPreviousTxnID();

        expectEqualField(expected, fromSle, "sfPreviousTxnID");
        expectEqualField(expected, fromBuilder, "sfPreviousTxnID");
    }

    {
        auto const& expected = previousTxnLgrSeqValue;

        auto const fromSle = entryFromSle.getPreviousTxnLgrSeq();
        auto const fromBuilder = entryFromBuilder.getPreviousTxnLgrSeq();

        expectEqualField(expected, fromSle, "sfPreviousTxnLgrSeq");
        expectEqualField(expected, fromBuilder, "sfPreviousTxnLgrSeq");
    }

    {
        auto const& expected = signingPubKeyValue;

        auto const fromSleOpt = entryFromSle.getSigningPubKey();
        auto const fromBuilderOpt = entryFromBuilder.getSigningPubKey();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfSigningPubKey");
        expectEqualField(expected, *fromBuilderOpt, "sfSigningPubKey");
    }

    {
        auto const& expected = masterKeyFormValue;

        auto const fromSleOpt = entryFromSle.getMasterKeyForm();
        auto const fromBuilderOpt = entryFromBuilder.getMasterKeyForm();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfMasterKeyForm");
        expectEqualField(expected, *fromBuilderOpt, "sfMasterKeyForm");
    }

    {
        auto const& expected = signingKeyFormValue;

        auto const fromSleOpt = entryFromSle.getSigningKeyForm();
        auto const fromBuilderOpt = entryFromBuilder.getSigningKeyForm();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfSigningKeyForm");
        expectEqualField(expected, *fromBuilderOpt, "sfSigningKeyForm");
    }

    {
        auto const& expected = domainValue;

        auto const fromSleOpt = entryFromSle.getDomain();
        auto const fromBuilderOpt = entryFromBuilder.getDomain();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfDomain");
        expectEqualField(expected, *fromBuilderOpt, "sfDomain");
    }

    {
        auto const& expected = signatureValue;

        auto const fromSleOpt = entryFromSle.getSignature();
        auto const fromBuilderOpt = entryFromBuilder.getSignature();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfSignature");
        expectEqualField(expected, *fromBuilderOpt, "sfSignature");
    }

    {
        auto const& expected = manifestIDValue;

        auto const fromSleOpt = entryFromSle.getManifestID();
        auto const fromBuilderOpt = entryFromBuilder.getManifestID();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfManifestID");
        expectEqualField(expected, *fromBuilderOpt, "sfManifestID");
    }

    EXPECT_EQ(entryFromSle.getKey(), index);
    EXPECT_EQ(entryFromBuilder.getKey(), index);
}

// 3) Verify wrapper throws when constructed from wrong ledger entry type.
TEST(ManifestTests, WrapperThrowsOnWrongEntryType)
{
    UInt256 const index{3u};

    // Build a valid ledger entry of a different type
    // Ticket requires: Account, OwnerNode, TicketSequence, PreviousTxnID, PreviousTxnLgrSeq
    // Check requires: Account, Destination, SendMax, Sequence, OwnerNode, DestinationNode, PreviousTxnID, PreviousTxnLgrSeq
    TicketBuilder wrongBuilder{
        canonical_ACCOUNT(),
        canonical_UINT64(),
        canonical_UINT32(),
        canonical_UINT256(),
        canonical_UINT32()};
    auto wrongEntry = wrongBuilder.build(index);

    EXPECT_THROW(Manifest{wrongEntry.getSle()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong ledger entry type.
TEST(ManifestTests, BuilderThrowsOnWrongEntryType)
{
    UInt256 const index{4u};

    // Build a valid ledger entry of a different type
    TicketBuilder wrongBuilder{
        canonical_ACCOUNT(),
        canonical_UINT64(),
        canonical_UINT32(),
        canonical_UINT256(),
        canonical_UINT32()};
    auto wrongEntry = wrongBuilder.build(index);

    EXPECT_THROW(ManifestBuilder{wrongEntry.getSle()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
TEST(ManifestTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const accountValue = canonical_ACCOUNT();
    auto const publicKeyValue = canonical_VL();
    auto const sequenceValue = canonical_UINT32();
    auto const masterSignatureValue = canonical_VL();
    auto const ownerNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    ManifestBuilder builder{
        accountValue,
        publicKeyValue,
        sequenceValue,
        masterSignatureValue,
        ownerNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasSigningPubKey());
    EXPECT_FALSE(entry.getSigningPubKey().has_value());
    EXPECT_FALSE(entry.hasMasterKeyForm());
    EXPECT_FALSE(entry.getMasterKeyForm().has_value());
    EXPECT_FALSE(entry.hasSigningKeyForm());
    EXPECT_FALSE(entry.getSigningKeyForm().has_value());
    EXPECT_FALSE(entry.hasDomain());
    EXPECT_FALSE(entry.getDomain().has_value());
    EXPECT_FALSE(entry.hasSignature());
    EXPECT_FALSE(entry.getSignature().has_value());
    EXPECT_FALSE(entry.hasManifestID());
    EXPECT_FALSE(entry.getManifestID().has_value());
}
}
