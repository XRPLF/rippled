#include <xrpl/tx/ApplyContext.h>

#include <tests/libxrpl/helpers/Account.h>
#include <tests/libxrpl/helpers/TxTest.h>

#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxMeta.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>

namespace xrpl::test {

/**
 * A funded alice over an open ledger, plus a signed transaction to build an
 * ApplyContext around.
 */
struct ApplyContextTests : public ::testing::Test
{
public:
    TxTest env;
    Account const alice{"alice"};
    XRPAmount const fee{10};
    std::shared_ptr<STTx const> tx;

    ApplyContextTests()
    {
        env.createAccount(alice, XRP(10'000));
        transactions::AccountSetBuilder builder{alice.id()};
        builder.setSequence(env.getAccountRoot(alice.id()).getSequence());
        builder.setFee(fee);
        tx = builder.build(alice.pk(), alice.sk()).getSTTx();
    }

    /**
     * Build a ticket entry that is not in the ledger.
     *
     * @param seq The raw ticket sequence.
     * @return The new entry.
     */
    SLE::Pointer
    makeTicket(std::uint32_t seq) const
    {
        auto sle = std::make_shared<SLE>(keylet::ticket(alice.id(), SeqProxy::rawTicket(seq)));
        sle->setAccountID(sfAccount, alice.id());
        sle->setFieldU32(sfTicketSequence, seq);
        sle->setFieldU64(sfOwnerNode, 0);
        return sle;
    }
};

TEST_F(ApplyContextTests, discard_drops_pending_state_and_keeps_the_context_usable)
{
    ASSERT_NE(tx, nullptr);
    // Drops burned and amount delivered before the discard, and drops burned
    // after it. Only the last may reach the ledger.
    XRPAmount const discardedBurn{10};
    STAmount const discardedDelivery{XRPAmount{5}};
    XRPAmount const keptBurn{3};

    // A closed base makes apply() produce metadata, which an open ledger
    // does not.
    OpenView open(&env.getClosedLedger());
    ApplyContext ctx(env.getServiceRegistry(), open, *tx, tesSUCCESS, fee, ApplyFlags::Retry);

    // Buffer an inserted entry, a modified entry, destroyed drops and a
    // delivered amount through the context's own surface.
    auto const stale = makeTicket(1);
    ctx.view().insert(stale);
    auto const account = ctx.view().peek(keylet::account(alice.id()));
    ASSERT_NE(account, nullptr);
    auto const baseSeq = account->getFieldU32(sfSequence);
    account->setFieldU32(sfSequence, baseSeq + 1);
    ctx.view().update(account);
    ctx.destroyXRP(discardedBurn);
    ctx.deliver(discardedDelivery);
    ASSERT_EQ(ctx.size(), 2);

    ctx.discard();

    // Reads fall through to the open ledger again and the flags survive.
    EXPECT_EQ(ctx.size(), 0);
    EXPECT_FALSE(ctx.view().exists(keylet::unchecked(stale->key())));
    auto const reread = ctx.view().read(keylet::account(alice.id()));
    ASSERT_NE(reread, nullptr);
    EXPECT_EQ(reread->getFieldU32(sfSequence), baseSeq);
    EXPECT_EQ(ctx.view().flags(), ApplyFlags::Retry);

    // Only changes made after the discard reach the target view.
    auto const fresh = makeTicket(2);
    ctx.view().insert(fresh);
    ctx.destroyXRP(keptBurn);
    auto const outcome = ctx.apply(tesSUCCESS);
    ASSERT_TRUE(outcome.metadata.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) checked by ASSERT_TRUE above
    EXPECT_FALSE(outcome.metadata->getDeliveredAmount().has_value());
    EXPECT_FALSE(open.exists(keylet::unchecked(stale->key())));
    EXPECT_TRUE(open.exists(keylet::unchecked(fresh->key())));
    auto const applied = open.read(keylet::account(alice.id()));
    ASSERT_NE(applied, nullptr);
    EXPECT_EQ(applied->getFieldU32(sfSequence), baseSeq);

    // OpenView buffers the burn without touching its header, so flush into a
    // real Ledger to see it: only the post-discard burn is gone, not the
    // discarded one as well.
    Ledger const& prev = env.getClosedLedger();
    Ledger next(prev, prev.header().closeTime + prev.header().closeTimeResolution);
    open.apply(next);
    EXPECT_EQ(next.header().drops, prev.header().drops - keptBurn);
}

}  // namespace xrpl::test
