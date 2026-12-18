#include <xrpl/ledger/entries/TicketEntry.h>

#include <tests/libxrpl/ledger/EntryTestHelpers.h>

#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SeqProxy.h>

#include <gtest/gtest.h>

namespace xrpl::test {

TEST(TicketEntryTests, constructors)
{
    EntryTestEnv e;

    SeqProxy const ticketSeq = SeqProxy::rawTicket(2);

    expectKeylet<TicketEntry>(
        e,
        keylet::ticket(e.alice.id(), ticketSeq),
        "ticket(id, ticketSeq)",
        e.alice.id(),
        ticketSeq);

    expectKeylet<TicketEntry>(e, keylet::ticket(e.someID()), "ticket(UInt256)", e.someID());
}

TEST(TicketEntryTests, make_new)
{
    EntryTestEnv e;

    SeqProxy const ticketSeq = SeqProxy::rawTicket(2);
    auto const key = keylet::ticket(e.alice.id(), ticketSeq);

    auto ticket = TicketEntryW::makeNew(e.alice.id(), ticketSeq, e.apply());
    ASSERT_TRUE(ticket.exists());
    EXPECT_EQ(ticket.keylet().key, key.key);
    EXPECT_EQ(ticket.keylet().type, key.type);
    ASSERT_FALSE(e.apply().exists(key));

    ticket.insertIntoView();
    EXPECT_TRUE(e.apply().exists(key));
}

}  // namespace xrpl::test
