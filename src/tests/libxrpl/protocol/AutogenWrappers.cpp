#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol_autogen/ledger_entries/Check.h>
#include <xrpl/protocol_autogen/ledger_entries/Ticket.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>
#include <xrpl/protocol_autogen/transactions/OfferCancel.h>

#include <gtest/gtest.h>
#include <protocol_autogen/TestHelpers.h>

#include <memory>
#include <stdexcept>
#include <string>

// The generated wrappers share one template for the copy constructors and the
// type checks, so one pair of types covers that code for every type. The
// generated per-type tests in protocol_autogen/ cover the fields of each type.

namespace xrpl {

namespace {

struct Keys
{
    PublicKey pk;
    SecretKey sk;
};

Keys
makeKeys(char const* seed)
{
    auto [pk, sk] = generateKeyPair(KeyType::Secp256k1, generateSeed(seed));
    return {.pk = pk, .sk = sk};
}

transactions::OfferCancel
makeOfferCancel(Keys const& keys)
{
    transactions::OfferCancelBuilder builder{
        calcAccountID(keys.pk), canonical_UINT32(), 1, canonical_AMOUNT()};
    builder.setTicketSequence(canonical_UINT32());
    return builder.build(keys.pk, keys.sk);
}

ledger_entries::Ticket
makeTicket(UInt256 const& index)
{
    ledger_entries::TicketBuilder builder{
        canonical_ACCOUNT(),
        canonical_UINT64(),
        canonical_UINT32(),
        canonical_UINT256(),
        canonical_UINT32()};
    return builder.build(index);
}

}  // namespace

TEST(AutogenWrappers, transaction_builder_from_sttx_round_trip)
{
    auto const keys = makeKeys("autogenFromTx");
    auto const tx = makeOfferCancel(keys);

    transactions::OfferCancelBuilder builderFromTx{tx.getSTTx()};
    auto const rebuilt = builderFromTx.build(keys.pk, keys.sk);

    std::string reason;
    EXPECT_TRUE(rebuilt.validate(reason)) << reason;
    EXPECT_EQ(rebuilt.getAccount(), tx.getAccount());
    EXPECT_EQ(rebuilt.getSequence(), tx.getSequence());
    EXPECT_EQ(rebuilt.getFee(), tx.getFee());
    EXPECT_EQ(rebuilt.getOfferSequence(), tx.getOfferSequence());
    EXPECT_EQ(rebuilt.getTicketSequence(), tx.getTicketSequence());
    EXPECT_TRUE(rebuilt.hasTicketSequence());
}

TEST(AutogenWrappers, transaction_wrong_type_throws)
{
    auto const keys = makeKeys("autogenWrongTx");
    auto const tx = makeOfferCancel(keys);

    EXPECT_THROW(transactions::AccountSet{tx.getSTTx()}, std::runtime_error);
    EXPECT_THROW(transactions::AccountSetBuilder{tx.getSTTx()}, std::runtime_error);
}

TEST(AutogenWrappers, ledger_entry_builder_from_sle_round_trip)
{
    UInt256 const index{2u};
    auto const entry = makeTicket(index);
    auto const sle = std::make_shared<SLE>(*entry.getSle());

    ledger_entries::TicketBuilder builderFromSle{sle};
    EXPECT_TRUE(builderFromSle.validate());
    auto const fromBuilder = builderFromSle.build(index);
    ledger_entries::Ticket const fromSle{sle};

    for (auto const* e : {&fromBuilder, &fromSle})
    {
        EXPECT_TRUE(e->validate());
        EXPECT_EQ(e->getKey(), index);
        EXPECT_EQ(e->getAccount(), entry.getAccount());
        EXPECT_EQ(e->getOwnerNode(), entry.getOwnerNode());
        EXPECT_EQ(e->getTicketSequence(), entry.getTicketSequence());
        EXPECT_EQ(e->getPreviousTxnID(), entry.getPreviousTxnID());
        EXPECT_EQ(e->getPreviousTxnLgrSeq(), entry.getPreviousTxnLgrSeq());
    }
}

TEST(AutogenWrappers, ledger_entry_wrong_type_throws)
{
    auto const entry = makeTicket(UInt256{3u});

    EXPECT_THROW(ledger_entries::Check{entry.getSle()}, std::runtime_error);
    EXPECT_THROW(ledger_entries::CheckBuilder{entry.getSle()}, std::runtime_error);
}

}  // namespace xrpl
