#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol_autogen/transactions/ConfidentialMPTClawback.h>
#include <xrpl/protocol_autogen/transactions/ConfidentialMPTConvert.h>
#include <xrpl/protocol_autogen/transactions/ConfidentialMPTConvertBack.h>
#include <xrpl/protocol_autogen/transactions/ConfidentialMPTSend.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <helpers/TxTest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xrpl::test {
namespace {

// The preflight checks of the confidential transactions under
// ConfidentialTransferLattice. A transaction that passes preflight here
// fails later (no issuance exists), so "passes preflight" is a result that
// is not a tem code.

using Bytes = std::vector<std::uint8_t>;

Slice
slice(Bytes const& bytes)
{
    return {bytes.data(), bytes.size()};
}

struct Fixture
{
    explicit Fixture(FeatureBitset features) : env(features)
    {
        env.createAccount(issuer, XRP(10'000));
        env.createAccount(alice, XRP(10'000));
        env.createAccount(bob, XRP(10'000));
    }

    TxTest env;
    Account const issuer{"issuer"};
    Account const alice{"alice"};
    Account const bob{"bob"};
    MPTID const issuance = makeMptID(1, issuer);
};

Bytes const kCiphertext(kLatticeMaxCiphertextLength, 0x01);
Bytes const kCiphertextOver(kLatticeMaxCiphertextLength + 1, 0x01);
Bytes const kKey(kLatticePublicKeyLength, 0x02);
Bytes const kKeyOver(kLatticePublicKeyLength + 1, 0x02);
Bytes const kProof(kLatticeMaxProofLength, 0x03);
Bytes const kProofOver(kLatticeMaxProofLength + 1, 0x03);
Bytes const kEmpty;

TER
convert(
    Fixture& s,
    std::uint64_t amount,
    Bytes const& holder = kCiphertext,
    Bytes const* key = nullptr,
    Bytes const* proof = nullptr)
{
    transactions::ConfidentialMPTConvertBuilder builder(
        s.alice, s.issuance, amount, slice(holder), slice(kCiphertext), uint256{});
    if (key != nullptr)
        builder.setHolderEncryptionKey(slice(*key));
    if (proof != nullptr)
        builder.setZKProof(slice(*proof));
    return s.env.submit(builder, s.alice).ter;
}

TER
convertBack(Fixture& s, std::uint64_t amount, Bytes const& proof = kProof)
{
    transactions::ConfidentialMPTConvertBackBuilder builder(
        s.alice,
        s.issuance,
        amount,
        slice(kCiphertext),
        slice(kCiphertext),
        uint256{},
        slice(proof),
        slice(kEmpty));
    return s.env.submit(builder, s.alice).ter;
}

TER
send(Fixture& s, Bytes const& destination = kCiphertext, Bytes const& proof = kProof)
{
    transactions::ConfidentialMPTSendBuilder builder(
        s.alice,
        s.issuance,
        s.bob,
        slice(kCiphertext),
        slice(destination),
        slice(kCiphertext),
        slice(proof),
        slice(kEmpty),
        slice(kEmpty));
    return s.env.submit(builder, s.alice).ter;
}

TER
clawback(Fixture& s, std::uint64_t amount, Bytes const& proof = kProof)
{
    transactions::ConfidentialMPTClawbackBuilder builder(
        s.issuer, s.issuance, s.alice, amount, slice(proof));
    return s.env.submit(builder, s.issuer).ter;
}

}  // namespace

TEST(ConfidentialMPTLattice, convert_refuses_an_amount_over_32_bits)
{
    Fixture s(allFeatures());
    EXPECT_EQ(convert(s, kLatticeMaxAmount + 1), temBAD_AMOUNT);
    EXPECT_FALSE(isTemMalformed(convert(s, kLatticeMaxAmount)));
    EXPECT_FALSE(isTemMalformed(convert(s, 1)));
}

TEST(ConfidentialMPTLattice, convert_checks_lattice_lengths)
{
    Fixture s(allFeatures());
    EXPECT_EQ(convert(s, 1, kCiphertextOver), temBAD_CIPHERTEXT);
    EXPECT_EQ(convert(s, 1, kEmpty), temBAD_CIPHERTEXT);
    EXPECT_FALSE(isTemMalformed(convert(s, 1, kCiphertext, &kKey, &kProof)));
    EXPECT_EQ(convert(s, 1, kCiphertext, &kKeyOver, &kProof), temMALFORMED);
    EXPECT_EQ(convert(s, 1, kCiphertext, &kKey, &kProofOver), temMALFORMED);
    EXPECT_EQ(convert(s, 1, kCiphertext, &kKey, nullptr), temMALFORMED) << "a key without a proof";
    EXPECT_EQ(convert(s, 1, kCiphertext, nullptr, &kProof), temMALFORMED)
        << "a proof without a key";
}

TEST(ConfidentialMPTLattice, convert_back_refuses_an_amount_over_32_bits)
{
    Fixture s(allFeatures());
    EXPECT_EQ(convertBack(s, kLatticeMaxAmount + 1), temBAD_AMOUNT);
    EXPECT_EQ(convertBack(s, 0), temBAD_AMOUNT);
    EXPECT_FALSE(isTemMalformed(convertBack(s, kLatticeMaxAmount)));
    EXPECT_EQ(convertBack(s, 1, kProofOver), temMALFORMED);
}

TEST(ConfidentialMPTLattice, send_checks_lattice_lengths)
{
    Fixture s(allFeatures());
    EXPECT_FALSE(isTemMalformed(send(s)));
    EXPECT_EQ(send(s, kCiphertextOver), temBAD_CIPHERTEXT);
    EXPECT_EQ(send(s, kCiphertext, kProofOver), temMALFORMED);
    EXPECT_EQ(send(s, kCiphertext, kEmpty), temMALFORMED);
}

TEST(ConfidentialMPTLattice, clawback_refuses_an_amount_over_32_bits)
{
    Fixture s(allFeatures());
    EXPECT_EQ(clawback(s, kLatticeMaxAmount + 1), temBAD_AMOUNT);
    EXPECT_FALSE(isTemMalformed(clawback(s, kLatticeMaxAmount)));
    EXPECT_EQ(clawback(s, 1, kProofOver), temMALFORMED);
}

TEST(ConfidentialMPTLattice, without_the_amendment_the_ec_checks_hold)
{
    // Without ConfidentialTransferLattice the EC lengths decide: a lattice
    // ciphertext or proof is refused, and an amount over 32 bits is not.
    Fixture s(allFeatures() - featureConfidentialTransferLattice);
    EXPECT_EQ(convert(s, kLatticeMaxAmount + 1), temBAD_CIPHERTEXT);
    EXPECT_EQ(send(s), temBAD_CIPHERTEXT);
    EXPECT_EQ(clawback(s, kLatticeMaxAmount + 1), temMALFORMED);
    EXPECT_EQ(convertBack(s, kLatticeMaxAmount + 1), temMALFORMED);
}

TEST(ConfidentialMPTLattice, needs_confidential_transfer)
{
    Fixture s(allFeatures() - featureConfidentialTransfer);
    EXPECT_EQ(convert(s, 1), temDISABLED);
    EXPECT_EQ(convertBack(s, 1), temDISABLED);
    EXPECT_EQ(send(s), temDISABLED);
    EXPECT_EQ(clawback(s, 1), temDISABLED);
}

}  // namespace xrpl::test
