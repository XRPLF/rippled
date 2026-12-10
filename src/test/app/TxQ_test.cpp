#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/Env_ss.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/batch.h>
#include <test/jtx/credentials.h>
#include <test/jtx/delegate.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/last_ledger_sequence.h>
#include <test/jtx/multisign.h>
#include <test/jtx/noop.h>
#include <test/jtx/offer.h>
#include <test/jtx/owners.h>
#include <test/jtx/pay.h>
#include <test/jtx/regkey.h>
#include <test/jtx/require.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/trust.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/TxQ.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/applySteps.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::test {

class TxQPosNegFlows_test : public beast::unit_test::Suite
{
    static constexpr FeeLevel64 kBaseFeeLevel{TxQ::kBaseLevel};
    static constexpr FeeLevel64 kMinEscalationFeeLevel = kBaseFeeLevel * 500;

    static void
    fillQueue(jtx::Env& env, jtx::Account const& account)
    {
        auto const metrics = env.app().getTxQ().getMetrics(*env.current());
        for (int i = metrics.txInLedger; i <= metrics.txPerLedger; ++i)
            env(noop(account));
    }

    static auto
    openLedgerCost(jtx::Env& env)
    {
        using namespace jtx;

        auto const& view = *env.current();
        auto const base = [&view] {
            auto base = view.fees().base;
            if (!base)
                base += 1;
            return base;
        }();

        // Don't care about the overflow flag
        auto const& metrics = env.app().getTxQ().getMetrics(view);
        return toDrops(metrics.openLedgerFeeLevel, base) + 1;
    }

    // Get a fee level of a transaction made by an account
    // This fee level is used to ensure we can place transaction into TxQ
    static auto
    txFeeLevelByAccount(jtx::Env& env, jtx::Account const& account)
    {
        using namespace jtx;

        auto const& txq = env.app().getTxQ();
        auto const& txs = txq.getAccountTxs(account.id());

        return txs.begin()->feeLevel.fee();
    }

    // Calculating expected median fee level based on known fee levels of median
    // transaction levels.
    static auto
    calcMedFeeLevel(FeeLevel64 const feeLevel1, FeeLevel64 const feeLevel2)
    {
        FeeLevel64 const expectedMedFeeLevel = (feeLevel1 + feeLevel2 + FeeLevel64{1}) / 2;

        return std::max(expectedMedFeeLevel, kMinEscalationFeeLevel).fee();
    }

    static auto
    calcMedFeeLevel(FeeLevel64 const feeLevel)
    {
        return calcMedFeeLevel(feeLevel, feeLevel);
    }

    std::size_t
    initFee(
        jtx::Env& env,
        std::size_t expectedPerLedger,
        std::size_t ledgersInQueue,
        std::uint32_t base,
        std::uint32_t reserve,
        std::uint32_t increment)
    {
        // Run past the flag ledger so that a Fee change vote occurs and
        // lowers the reserve fee. (It also activates all supported
        // amendments.) This will allow creating accounts with lower
        // reserves and balances.
        for (auto i = env.current()->seq(); i <= 257; ++i)
            env.close();
        // The ledger after the flag ledger creates all the
        // fee (1) and amendment (numUpVotedAmendments())
        // pseudotransactions. The queue treats the fees on these
        // transactions as though they are ordinary transactions.
        auto const flagPerLedger = 1 + xrpl::detail::numUpVotedAmendments();
        auto const flagMaxQueue = ledgersInQueue * flagPerLedger;
        checkMetrics(*this, env, 0, flagMaxQueue, 0, flagPerLedger);

        // Pad a couple of txs with normal fees so the median comes
        // back down to normal
        env(noop(env.master));
        env(noop(env.master));

        // Close the ledger with a delay, which causes all the TxQ
        // metrics to reset to defaults, EXCEPT the maxQueue size.
        using namespace std::chrono_literals;
        env.close(env.now() + 5s, 10000ms);
        checkMetrics(*this, env, 0, flagMaxQueue, 0, expectedPerLedger);
        auto const fees = env.current()->fees();
        BEAST_EXPECT(fees.base == XRPAmount{base});
        BEAST_EXPECT(fees.reserve == XRPAmount{reserve});
        BEAST_EXPECT(fees.increment == XRPAmount{increment});

        return flagMaxQueue;
    }

public:
    void
    testQueueSeq()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("queue sequence");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const charlie = Account("charlie");
        auto const daria = Account("daria");
        auto const elmo = Account("elmo");
        auto const fred = Account("fred");
        auto const gwen = Account("gwen");
        auto const hank = Account("hank");
        auto const iris = Account("iris");

        auto const queued = Ter(terQUEUED);
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // Create several accounts while the fee is cheap so they all apply.
        env.fund(XRP(50000), noripple(alice, bob, charlie, daria));
        checkMetrics(*this, env, 0, std::nullopt, 4, 3);

        // Alice - price starts exploding: held
        env(noop(alice), queued);
        checkMetrics(*this, env, 1, std::nullopt, 4, 3);

        // Bob with really high fee - applies
        env(noop(bob), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 1, std::nullopt, 5, 3);

        // Daria with low fee: hold
        env(noop(daria), Fee(baseFee * 100), queued);
        checkMetrics(*this, env, 2, std::nullopt, 5, 3);

        env.close();
        // Verify that the held transactions got applied
        checkMetrics(*this, env, 0, 10, 2, 5);

        //////////////////////////////////////////////////////////////

        // Make some more accounts. We'll need them later to abuse the queue.
        env.fund(XRP(50000), noripple(elmo, fred, gwen, hank));
        checkMetrics(*this, env, 0, 10, 6, 5);

        // Now get a bunch of transactions held.
        env(noop(alice), Fee(baseFee * 1.2), queued);
        checkMetrics(*this, env, 1, 10, 6, 5);

        env(noop(bob), Fee(baseFee), queued);  // won't clear the queue
        env(noop(charlie), Fee(baseFee * 2), queued);
        env(noop(daria), Fee(baseFee * 1.5), queued);
        env(noop(elmo), Fee(baseFee * 1.1), queued);
        env(noop(fred), Fee(baseFee * 1.9), queued);
        env(noop(gwen), Fee(baseFee * 1.6), queued);
        env(noop(hank), Fee(baseFee * 1.8), queued);
        checkMetrics(*this, env, 8, 10, 6, 5);

        env.close();
        // Verify that the held transactions got applied
        checkMetrics(*this, env, 1, 12, 7, 6);

        // Bob's transaction is still stuck in the queue.

        //////////////////////////////////////////////////////////////

        // Hank sends another txn
        env(noop(hank), Fee(baseFee), queued);
        // But he's not going to leave it in the queue
        checkMetrics(*this, env, 2, 12, 7, 6);

        // Hank sees his txn got held and bumps the fee,
        // but doesn't even bump it enough to requeue
        env(noop(hank), Fee(baseFee * 1.1), Ter(telCAN_NOT_QUEUE_FEE));
        checkMetrics(*this, env, 2, 12, 7, 6);

        // Hank sees his txn got held and bumps the fee,
        // enough to requeue, but doesn't bump it enough to
        // apply to the ledger
        env(noop(hank), Fee(baseFee * 600), queued);
        // But he's not going to leave it in the queue
        checkMetrics(*this, env, 2, 12, 7, 6);

        // Hank sees his txn got held and bumps the fee,
        // high enough to get into the open ledger, because
        // he doesn't want to wait.
        env(noop(hank), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 1, 12, 8, 6);

        // Hank then sends another, less important txn
        // (In addition to the metrics, this will verify that
        //  the original txn got removed.)
        env(noop(hank), Fee(baseFee * 2), queued);
        checkMetrics(*this, env, 2, 12, 8, 6);

        env.close();

        // Verify that bob and hank's txns were applied
        checkMetrics(*this, env, 0, 16, 2, 8);

        // Close again with a simulated time leap to
        // reset the escalation limit down to minimum
        env.close(env.now() + 5s, 10000ms);
        checkMetrics(*this, env, 0, 16, 0, 3);
        // Then close once more without the time leap
        // to reset the queue maxsize down to minimum
        env.close();
        checkMetrics(*this, env, 0, 6, 0, 3);

        //////////////////////////////////////////////////////////////

        static constexpr auto kLargeFeeMultiplier = 700;
        auto const largeFee = baseFee * kLargeFeeMultiplier;

        // Stuff the ledger and queue so we can verify that
        // stuff gets kicked out.
        env(noop(hank), Fee(largeFee));
        env(noop(gwen), Fee(largeFee));
        env(noop(fred), Fee(largeFee));
        env(noop(elmo), Fee(largeFee));
        checkMetrics(*this, env, 0, 6, 4, 3);

        // Use explicit fees so we can control which txn
        // will get dropped
        // This one gets into the queue, but gets dropped when the
        // higher fee one is added later.
        env(noop(daria), Fee(baseFee * 1.5), queued);
        // These stay in the queue.
        env(noop(elmo), Fee(baseFee * 1.6), queued);
        env(noop(fred), Fee(baseFee * 1.7), queued);
        env(noop(gwen), Fee(baseFee * 1.8), queued);
        env(noop(hank), Fee(baseFee * 1.9), queued);
        env(noop(alice), Fee(baseFee * 2.0), queued);

        // Queue is full now.
        checkMetrics(*this, env, 6, 6, 4, 3, txFeeLevelByAccount(env, daria) + 1);
        // Try to add another transaction with the default (low) fee,
        // it should fail because the queue is full.
        env(noop(charlie), Ter(telCAN_NOT_QUEUE_FULL));

        // Add another transaction, with a higher fee,
        // Not high enough to get into the ledger, but high
        // enough to get into the queue (and kick somebody out)
        env(noop(charlie), Fee(baseFee * 10), queued);

        // Queue is still full, of course, but the min fee has gone up
        checkMetrics(*this, env, 6, 6, 4, 3, txFeeLevelByAccount(env, elmo) + 1);

        // Close out the ledger, the transactions are accepted, the
        // queue is cleared, then the localTxs are retried. At this
        // point, daria's transaction that was dropped from the queue
        // is put back in. Neat.
        env.close();
        // clang-format off
        checkMetrics(*this, env, 2, 8, 5, 4, kBaseFeeLevel.fee(), calcMedFeeLevel(FeeLevel64{kBaseFeeLevel.fee() * kLargeFeeMultiplier}));
        // clang-format on

        env.close();
        checkMetrics(*this, env, 0, 10, 2, 5);

        //////////////////////////////////////////////////////////////

        // Attempt to put a transaction in the queue for an account
        // that is not yet funded.
        env.memoize(iris);

        env(noop(alice));
        env(noop(bob));
        env(noop(charlie));
        env(noop(daria));
        env(pay(alice, iris, XRP(1000)), queued);
        env(noop(iris), Seq(1), Fee(baseFee * 2), Ter(terNO_ACCOUNT));
        checkMetrics(*this, env, 1, 10, 6, 5);

        env.close();
        checkMetrics(*this, env, 0, 12, 1, 6);

        env.require(Balance(iris, XRP(1000)));
        BEAST_EXPECT(env.seq(iris) == 11);

        //////////////////////////////////////////////////////////////
        // Cleanup:

        // Create a few more transactions, so that
        // we can be sure that there's one in the queue when the
        // test ends and the TxQ is destructed.

        auto metrics = env.app().getTxQ().getMetrics(*env.current());
        BEAST_EXPECT(metrics.txCount == 0);

        // Stuff the ledger.
        for (int i = metrics.txInLedger; i <= metrics.txPerLedger; ++i)
        {
            env(noop(env.master));
        }

        // Queue one straightforward transaction
        env(noop(env.master), Fee(baseFee * 2), queued);
        ++metrics.txCount;

        checkMetrics(
            *this,
            env,
            metrics.txCount,
            metrics.txQMaxSize,
            metrics.txPerLedger + 1,
            metrics.txPerLedger);
    }

    void
    testQueueTicket()
    {
        using namespace jtx;
        testcase("queue ticket");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));

        auto const alice = Account("alice");

        auto const queued = Ter(terQUEUED);
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // Fund alice and then fill the ledger.
        env.fund(XRP(50000), noripple(alice));
        env(noop(alice));
        env(noop(alice));
        env(noop(alice));
        checkMetrics(*this, env, 0, std::nullopt, 4, 3);

        //////////////////////////////////////////////////////////////////

        // Alice requests tickets, but that transaction is queued.  So
        // Alice can't queue ticketed transactions yet.
        std::uint32_t const tkt1{env.seq(alice) + 1};
        env(ticket::create(alice, 250), Seq(tkt1 - 1), queued);

        env(noop(alice), ticket::Use(tkt1 - 2), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 - 1), Ter(terPRE_TICKET));
        env.require(Owners(alice, 0), Tickets(alice, 0));
        checkMetrics(*this, env, 1, std::nullopt, 4, 3);

        env.close();
        env.require(Owners(alice, 250), Tickets(alice, 250));
        checkMetrics(*this, env, 0, 8, 1, 4);
        BEAST_EXPECT(env.seq(alice) == tkt1 + 250);

        //////////////////////////////////////////////////////////////////

        // Unlike queued sequence-based transactions, ticket-based
        // transactions _do_ move out of the queue largest fee first,
        // even within one account, since they can be applied in any order.
        // Demonstrate that.

        // Fill the ledger so we can start queuing things.
        env(noop(alice), ticket::Use(tkt1 + 1), Fee(baseFee * 1.1));
        env(noop(alice), ticket::Use(tkt1 + 2), Fee(baseFee * 1.2));
        env(noop(alice), ticket::Use(tkt1 + 3), Fee(baseFee * 1.3));
        env(noop(alice), ticket::Use(tkt1 + 4), Fee(baseFee * 1.4));
        env(noop(alice), ticket::Use(tkt1 + 5), Fee(baseFee * 1.5), queued);
        auto const expectedMinFeeLevel = txFeeLevelByAccount(env, alice) + 1;
        env(noop(alice), ticket::Use(tkt1 + 6), Fee(baseFee * 1.6), queued);
        env(noop(alice), ticket::Use(tkt1 + 7), Fee(baseFee * 1.7), queued);
        env(noop(alice), ticket::Use(tkt1 + 8), Fee(baseFee * 1.8), queued);
        env(noop(alice), ticket::Use(tkt1 + 9), Fee(baseFee * 1.9), queued);
        env(noop(alice), ticket::Use(tkt1 + 10), Fee(baseFee * 2.0), queued);
        env(noop(alice), ticket::Use(tkt1 + 11), Fee(baseFee * 2.1), queued);
        env(noop(alice), ticket::Use(tkt1 + 12), Fee(baseFee * 2.2), queued);
        env(noop(alice), ticket::Use(tkt1 + 13), Fee(baseFee * 2.3), Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 8, 8, 5, 4, expectedMinFeeLevel);

        // Check which of the queued transactions got into the ledger by
        // attempting to replace them.
        //  o Get tefNO_TICKET if the ticket has already been used.
        //  o Get telCAN_NOT_QUEUE_FEE if the transaction is still in the queue.
        env.close();
        env.require(Owners(alice, 240), Tickets(alice, 240));

        // These 4 went straight to the ledger:
        env(noop(alice), ticket::Use(tkt1 + 1), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 2), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 3), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 4), Ter(tefNO_TICKET));

        // These two are still in the TxQ:
        env(noop(alice), ticket::Use(tkt1 + 5), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), ticket::Use(tkt1 + 6), Ter(telCAN_NOT_QUEUE_FEE));

        // These six were moved from the queue into the open ledger
        // since those with the highest fees go first.
        env(noop(alice), ticket::Use(tkt1 + 7), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 8), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 9), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 10), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 11), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 12), Ter(tefNO_TICKET));

        // This last one was moved from the local transactions into
        // the queue.
        env(noop(alice), ticket::Use(tkt1 + 13), Ter(telCAN_NOT_QUEUE_FEE));

        checkMetrics(*this, env, 3, 10, 6, 5);

        //////////////////////////////////////////////////////////////////

        // Do some experiments with putting sequence-based transactions
        // into the queue while there are ticket-based transactions
        // already in the queue.

        // Alice still has three ticket-based transactions in the queue.
        // The fee is escalated so unless we pay a sufficient fee
        // transactions will go straight to the queue.
        std::uint32_t const nextSeq{env.seq(alice)};
        env(noop(alice), Seq(nextSeq + 1), Ter(terPRE_SEQ));
        env(noop(alice), Seq(nextSeq - 1), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 0), queued);

        // Now that nextSeq is in the queue, we should be able to queue
        // nextSeq + 1.
        env(noop(alice), Seq(nextSeq + 1), queued);

        // Fill the queue with sequence-based transactions.  When the
        // ledger closes we should find the three ticket-based
        // transactions gone from the queue (because they had the
        // highest fee).  Then the earliest of the sequence-based
        // transactions should also be gone from the queue.
        env(noop(alice), Seq(nextSeq + 2), queued);
        env(noop(alice), Seq(nextSeq + 3), queued);
        env(noop(alice), Seq(nextSeq + 4), queued);
        env(noop(alice), Seq(nextSeq + 5), queued);
        env(noop(alice), Seq(nextSeq + 6), queued);
        env(noop(alice), Seq(nextSeq + 7), Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 10, 10, 6, 5, 257);

        // Check which of the queued transactions got into the ledger by
        // attempting to replace them.
        //  o Get tefNo_TICKET if the ticket has already been used.
        //  o Get tefPAST_SEQ if the sequence moved out of the queue.
        //  o Get telCAN_NOT_QUEUE_FEE if the transaction is still in
        //    the queue.
        env.close();
        env.require(Owners(alice, 237), Tickets(alice, 237));

        // The four ticket-based transactions went out first, since
        // they paid the highest fee.
        env(noop(alice), ticket::Use(tkt1 + 4), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 5), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 12), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 13), Ter(tefNO_TICKET));

        // Three of the sequence-based transactions also moved out of
        // the queue.
        env(noop(alice), Seq(nextSeq + 1), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 2), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 3), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 4), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), Seq(nextSeq + 5), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), Seq(nextSeq + 6), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), Seq(nextSeq + 7), Ter(telCAN_NOT_QUEUE_FEE));

        checkMetrics(*this, env, 4, 12, 7, 6);
        BEAST_EXPECT(env.seq(alice) == nextSeq + 4);

        //////////////////////////////////////////////////////////////////

        // We haven't yet shown that ticket-based transactions can be added
        // to the queue in any order.  We should do that...
        std::uint32_t const tkt250 = tkt1 + 249;
        env(noop(alice), ticket::Use(tkt250 - 0), Fee(baseFee * 3.0), queued);
        env(noop(alice), ticket::Use(tkt1 + 14), Fee(baseFee * 2.9), queued);
        env(noop(alice), ticket::Use(tkt250 - 1), Fee(baseFee * 2.8), queued);
        env(noop(alice), ticket::Use(tkt1 + 15), Fee(baseFee * 2.7), queued);
        env(noop(alice), ticket::Use(tkt250 - 2), Fee(baseFee * 2.6), queued);
        env(noop(alice), ticket::Use(tkt1 + 16), Fee(baseFee * 2.5), queued);
        env(noop(alice), ticket::Use(tkt250 - 3), Fee(baseFee * 2.4), Ter(telCAN_NOT_QUEUE_FULL));
        env(noop(alice), ticket::Use(tkt1 + 17), Fee(baseFee * 2.3), Ter(telCAN_NOT_QUEUE_FULL));
        env(noop(alice), ticket::Use(tkt250 - 4), Fee(baseFee * 2.2), Ter(telCAN_NOT_QUEUE_FULL));
        env(noop(alice), ticket::Use(tkt1 + 18), Fee(baseFee * 2.1), Ter(telCAN_NOT_QUEUE_FULL));

        checkMetrics(*this, env, 10, 12, 7, 6);

        env.close();
        env.require(Owners(alice, 231), Tickets(alice, 231));

        // These three ticket-based transactions escaped the queue.
        env(noop(alice), ticket::Use(tkt1 + 14), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 15), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt1 + 16), Ter(tefNO_TICKET));

        // But these four ticket-based transactions are in the queue
        // now; they moved into the TxQ from local transactions.
        env(noop(alice), ticket::Use(tkt250 - 3), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), ticket::Use(tkt1 + 17), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), ticket::Use(tkt250 - 4), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), ticket::Use(tkt1 + 18), Ter(telCAN_NOT_QUEUE_FEE));

        // These three ticket-based transactions also escaped the queue.
        env(noop(alice), ticket::Use(tkt250 - 2), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt250 - 1), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt250 - 0), Ter(tefNO_TICKET));

        // These sequence-based transactions escaped the queue.
        env(noop(alice), Seq(nextSeq + 4), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 5), Ter(tefPAST_SEQ));

        // But these sequence-based transactions are still stuck in the queue.
        env(noop(alice), Seq(nextSeq + 6), Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), Seq(nextSeq + 7), Ter(telCAN_NOT_QUEUE_FEE));

        BEAST_EXPECT(env.seq(alice) == nextSeq + 6);
        checkMetrics(*this, env, 6, 14, 8, 7);

        //////////////////////////////////////////////////////////////////

        // Since we still have two ticket-based transactions in the queue
        // let's try replacing them.

        // The lowest fee ticket is baseFee * 2.1, trying to replace it
        env(noop(alice),
            ticket::Use(tkt1 + 18),
            Fee((baseFee * 2.1 * 1.25) - 1),
            Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), ticket::Use(tkt1 + 18), Fee((baseFee * 2.1 * 1.25) + 1), queued);

        // New lowest fee ticket is baseFee * 2.2
        env(noop(alice),
            ticket::Use(tkt250 - 4),
            Fee((baseFee * 2.2 * 1.25) - 1),
            Ter(telCAN_NOT_QUEUE_FEE));
        env(noop(alice), ticket::Use(tkt250 - 4), Fee((baseFee * 2.2 * 1.25) + 1), queued);

        env.close();
        env.require(Owners(alice, 227), Tickets(alice, 227));

        // Verify that all remaining transactions made it out of the TxQ.
        env(noop(alice), ticket::Use(tkt1 + 18), Ter(tefNO_TICKET));
        env(noop(alice), ticket::Use(tkt250 - 4), Ter(tefNO_TICKET));
        env(noop(alice), Seq(nextSeq + 4), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 5), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 6), Ter(tefPAST_SEQ));
        env(noop(alice), Seq(nextSeq + 7), Ter(tefPAST_SEQ));

        BEAST_EXPECT(env.seq(alice) == nextSeq + 8);
        checkMetrics(*this, env, 0, 16, 6, 8);
    }

    void
    testTecResult()
    {
        using namespace jtx;
        testcase("queue tec");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "2"}}));

        auto const alice = Account("alice");
        auto const gw = Account("gw");
        auto const usd = gw["USD"];

        checkMetrics(*this, env, 0, std::nullopt, 0, 2);

        // Create accounts
        env.fund(XRP(50000), noripple(alice, gw));
        checkMetrics(*this, env, 0, std::nullopt, 2, 2);
        env.close();
        checkMetrics(*this, env, 0, 4, 0, 2);

        // Alice creates an unfunded offer while the ledger is not full
        env(offer(alice, XRP(1000), usd(1000)), Ter(tecUNFUNDED_OFFER));
        checkMetrics(*this, env, 0, 4, 1, 2);

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 4, 3, 2);

        // Alice creates an unfunded offer that goes in the queue
        env(offer(alice, XRP(1000), usd(1000)), Ter(terQUEUED));
        checkMetrics(*this, env, 1, 4, 3, 2);

        // The offer comes out of the queue
        env.close();
        checkMetrics(*this, env, 0, 6, 1, 3);
    }

    void
    testLocalTxRetry()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("local tx retry");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "2"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const charlie = Account("charlie");

        auto const queued = Ter(terQUEUED);
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 2);

        // Create several accounts while the fee is cheap so they all apply.
        env.fund(XRP(50000), noripple(alice, bob, charlie));
        checkMetrics(*this, env, 0, std::nullopt, 3, 2);

        // Future transaction for Alice - fails
        env(noop(alice), Fee(openLedgerCost(env)), Seq(env.seq(alice) + 1), Ter(terPRE_SEQ));
        checkMetrics(*this, env, 0, std::nullopt, 3, 2);

        // Current transaction for Alice: held
        env(noop(alice), queued);
        checkMetrics(*this, env, 1, std::nullopt, 3, 2);

        // Alice - sequence is too far ahead, so won't queue.
        env(noop(alice), Seq(env.seq(alice) + 2), Ter(telCAN_NOT_QUEUE));
        checkMetrics(*this, env, 1, std::nullopt, 3, 2);

        // Bob with really high fee - applies
        env(noop(bob), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 1, std::nullopt, 4, 2);

        // Daria with low fee: hold
        env(noop(charlie), Fee(baseFee * 100), queued);
        checkMetrics(*this, env, 2, std::nullopt, 4, 2);

        // Alice with normal fee: hold
        env(noop(alice), Seq(env.seq(alice) + 1), queued);
        checkMetrics(*this, env, 3, std::nullopt, 4, 2);

        env.close();
        // Verify that the held transactions got applied
        // Alice's bad transaction applied from the
        // Local Txs.
        checkMetrics(*this, env, 0, 8, 4, 4);
    }

    void
    testLastLedgerSeq()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("last ledger sequence");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "2"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const charlie = Account("charlie");
        auto const daria = Account("daria");
        auto const edgar = Account("edgar");
        auto const felicia = Account("felicia");

        auto const queued = Ter(terQUEUED);
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 2);

        // Fund across several ledgers so the TxQ metrics stay restricted.
        env.fund(XRP(1000), noripple(alice, bob));
        env.close(env.now() + 5s, 10000ms);
        env.fund(XRP(1000), noripple(charlie, daria));
        env.close(env.now() + 5s, 10000ms);
        env.fund(XRP(1000), noripple(edgar, felicia));
        env.close(env.now() + 5s, 10000ms);

        checkMetrics(*this, env, 0, std::nullopt, 0, 2);
        env(noop(bob));
        env(noop(charlie));
        env(noop(daria));
        checkMetrics(*this, env, 0, std::nullopt, 3, 2);

        BEAST_EXPECT(env.current()->header().seq == 6);
        // Fail to queue an item with a low LastLedgerSeq
        env(noop(alice), LastLedgerSeq(7), Ter(telCAN_NOT_QUEUE));
        // Queue an item with a sufficient LastLedgerSeq.
        env(noop(alice), LastLedgerSeq(8), queued);

        static constexpr auto kLargeFeeMultiplier = 700;
        auto const largeFee = baseFee * kLargeFeeMultiplier;

        // Queue items with higher fees to force the previous
        // txn to wait.
        env(noop(bob), Fee(largeFee), queued);
        env(noop(charlie), Fee(largeFee), queued);
        env(noop(daria), Fee(largeFee), queued);
        env(noop(edgar), Fee(largeFee), queued);
        checkMetrics(*this, env, 5, std::nullopt, 3, 2);
        {
            auto const& txQ = env.app().getTxQ();
            auto aliceStat = txQ.getAccountTxs(alice.id());
            BEAST_EXPECT(aliceStat.size() == 1);
            BEAST_EXPECT(aliceStat.begin()->feeLevel == kBaseFeeLevel);
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            BEAST_EXPECT(aliceStat.begin()->lastValid && *aliceStat.begin()->lastValid == 8);
            BEAST_EXPECT(!aliceStat.begin()->consequences.isBlocker());

            auto bobStat = txQ.getAccountTxs(bob.id());
            BEAST_EXPECT(bobStat.size() == 1);
            BEAST_EXPECT(
                bobStat.begin()->feeLevel == FeeLevel64{kBaseFeeLevel.fee() * kLargeFeeMultiplier});
            BEAST_EXPECT(!bobStat.begin()->lastValid);
            BEAST_EXPECT(!bobStat.begin()->consequences.isBlocker());

            auto const noStat = txQ.getAccountTxs(Account::kMaster.id());
            BEAST_EXPECT(noStat.empty());
        }

        env.close();
        checkMetrics(*this, env, 1, 6, 4, 3);

        // Keep alice's transaction waiting.
        env(noop(bob), Fee(largeFee), queued);
        env(noop(charlie), Fee(largeFee), queued);
        env(noop(daria), Fee(largeFee), queued);
        env(noop(edgar), Fee(largeFee), queued);
        env(noop(felicia), Fee(largeFee - 1), queued);
        checkMetrics(*this, env, 6, 6, 4, 3, 257);

        env.close();
        // alice's transaction is still hanging around
        // clang-format off
        checkMetrics(*this, env, 1, 8, 5, 4, kBaseFeeLevel.fee(), kBaseFeeLevel.fee() * kLargeFeeMultiplier);
        // clang-format on
        BEAST_EXPECT(env.seq(alice) == 3);

        static constexpr auto kAnotherLargeFeeMultiplier = 800;
        auto const anotherLargeFee = baseFee * kAnotherLargeFeeMultiplier;
        // Keep alice's transaction waiting.
        // clang-format off
        env(noop(bob), Fee(anotherLargeFee), queued);
        env(noop(charlie), Fee(anotherLargeFee), queued);
        env(noop(daria), Fee(anotherLargeFee), queued);
        env(noop(daria), Fee(anotherLargeFee), Seq(env.seq(daria) + 1), queued);
        env(noop(edgar), Fee(anotherLargeFee), queued);
        env(noop(felicia), Fee(anotherLargeFee - 1), queued);
        env(noop(felicia), Fee(anotherLargeFee - 1), Seq(env.seq(felicia) + 1), queued);
        checkMetrics(*this, env, 8, 8, 5, 4, kBaseFeeLevel.fee() + 1, kBaseFeeLevel.fee() * kLargeFeeMultiplier);
        // clang-format on

        env.close();
        // alice's transaction expired without getting
        // into the ledger, so her transaction is gone,
        // though one of felicia's is still in the queue.
        // clang-format off
        checkMetrics(*this, env, 1, 10, 6, 5, kBaseFeeLevel.fee(), kBaseFeeLevel.fee() * kLargeFeeMultiplier);
        // clang-format on
        BEAST_EXPECT(env.seq(alice) == 3);
        BEAST_EXPECT(env.seq(felicia) == 7);

        env.close();
        // And now the queue is empty
        // clang-format off
        checkMetrics(*this, env, 0, 12, 1, 6, kBaseFeeLevel.fee(), kBaseFeeLevel.fee() * kAnotherLargeFeeMultiplier);
        // clang-format on
        BEAST_EXPECT(env.seq(alice) == 3);
        BEAST_EXPECT(env.seq(felicia) == 8);
    }

    void
    testZeroFeeTxn()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("zero transaction fee");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "2"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");

        auto const queued = Ter(terQUEUED);
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 2);

        // Fund across several ledgers so the TxQ metrics stay restricted.
        env.fund(XRP(1000), noripple(alice, bob));
        env.close(env.now() + 5s, 10000ms);
        env.fund(XRP(1000), noripple(carol));
        env.close(env.now() + 5s, 10000ms);

        // Fill the ledger
        env(noop(alice));
        env(noop(alice));
        env(noop(alice));
        checkMetrics(*this, env, 0, std::nullopt, 3, 2);

        env(noop(bob), queued);
        checkMetrics(*this, env, 1, std::nullopt, 3, 2);

        // Since Alice's queue is empty this blocker can go into her queue.
        env(regkey(alice, bob), Fee(0), queued);
        checkMetrics(*this, env, 2, std::nullopt, 3, 2);

        // Close out this ledger so we can get a maxsize
        env.close();
        checkMetrics(*this, env, 0, 6, 2, 3);

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 6, 4, 3);

        static constexpr auto kAliceFeeMultiplier = 3;
        auto feeAlice = baseFee * kAliceFeeMultiplier;
        auto seqAlice = env.seq(alice);
        for (int i = 0; i < 4; ++i)
        {
            env(noop(alice), Fee(feeAlice), Seq(seqAlice), queued);
            feeAlice = (feeAlice + 1) * 125 / 100;
            ++seqAlice;
        }
        checkMetrics(*this, env, 4, 6, 4, 3);

        // Bob adds a zero fee blocker to his queue.
        auto const seqBob = env.seq(bob);
        env(regkey(bob, alice), Fee(0), queued);
        checkMetrics(*this, env, 5, 6, 4, 3);

        // Carol fills the queue.
        auto feeCarol = feeAlice;
        auto seqCarol = env.seq(carol);
        for (int i = 0; i < 4; ++i)
        {
            env(noop(carol), Fee(feeCarol), Seq(seqCarol), queued);
            feeCarol = (feeCarol + 1) * 125 / 100;
            ++seqCarol;
        }
        // clang-format off
        checkMetrics(*this, env, 6, 6, 4, 3, (kBaseFeeLevel.fee() * kAliceFeeMultiplier) + 1);
        // clang-format on

        // Carol submits high enough to beat Bob's average fee which kicks
        // out Bob's queued transaction.  However Bob's transaction stays
        // in the localTx queue, so it will return to the TxQ next time
        // around.
        env(noop(carol), Fee(feeCarol), Seq(seqCarol), Ter(terQUEUED));

        env.close();
        // Some of Alice's transactions stay in the queue.  Bob's
        // transaction returns to the TxQ.
        checkMetrics(*this, env, 5, 8, 5, 4);
        BEAST_EXPECT(env.seq(alice) == seqAlice - 4);
        BEAST_EXPECT(env.seq(bob) == seqBob);
        BEAST_EXPECT(env.seq(carol) == seqCarol + 1);

        env.close();
        // The remaining queued transactions flush through to the ledger.
        checkMetrics(*this, env, 0, 10, 5, 5);
        BEAST_EXPECT(env.seq(alice) == seqAlice);
        BEAST_EXPECT(env.seq(bob) == seqBob + 1);
        BEAST_EXPECT(env.seq(carol) == seqCarol + 1);

        env.close();
        checkMetrics(*this, env, 0, 10, 0, 5);
        BEAST_EXPECT(env.seq(alice) == seqAlice);
        BEAST_EXPECT(env.seq(bob) == seqBob + 1);
        BEAST_EXPECT(env.seq(carol) == seqCarol + 1);
    }

    void
    testFailInPreclaim()
    {
        using namespace jtx;

        Env env(*this, makeConfig());
        testcase("fail in preclaim");

        auto const alice = Account("alice");
        auto const bob = Account("bob");

        env.fund(XRP(1000), noripple(alice));

        // These types of checks are tested elsewhere, but
        // this verifies that TxQ handles the failures as
        // expected.

        // Fail in preflight
        env(pay(alice, bob, XRP(-1000)), Ter(temBAD_AMOUNT));

        // Fail in preflight
        env(pay(alice, alice, XRP(100)), Ter(temREDUNDANT));

        // Fail in preclaim
        env(noop(alice), Fee(XRP(100000)), Ter(terINSUF_FEE_B));
    }

    void
    testQueuedTxFails()
    {
        using namespace jtx;
        testcase("queued tx fails");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "2"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");

        auto const queued = Ter(terQUEUED);

        checkMetrics(*this, env, 0, std::nullopt, 0, 2);

        env.fund(XRP(1000), noripple(alice, bob));

        checkMetrics(*this, env, 0, std::nullopt, 2, 2);

        // Fill the ledger
        env(noop(alice));
        checkMetrics(*this, env, 0, std::nullopt, 3, 2);

        // Put a transaction in the queue
        env(noop(alice), queued);
        checkMetrics(*this, env, 1, std::nullopt, 3, 2);

        // Now cheat, and bypass the queue.
        {
            auto const& jt = env.jt(noop(alice));
            BEAST_EXPECT(jt.stx);

            Env::ParsedResult parsed;

            env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
                auto const result = xrpl::apply(env.app(), view, *jt.stx, TapNone, env.journal);
                parsed.ter = result.ter;
                return result.applied;
            });
            env.postconditions(jt, parsed);
        }
        checkMetrics(*this, env, 1, std::nullopt, 4, 2);

        env.close();
        // Alice's queued transaction failed in TxQ::accept
        // with tefPAST_SEQ
        checkMetrics(*this, env, 0, 8, 0, 4);
    }

    void
    testMultiTxnPerAccount()
    {
        using namespace jtx;
        testcase("multi tx per account");

        Env env(
            *this,
            makeConfig(
                {{Keys::kMinimumTxnInLedgerStandalone, "3"}},
                {{Keys::kAccountReserve, "200"}, {Keys::kOwnerReserve, "50"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const charlie = Account("charlie");
        auto const daria = Account("daria");

        auto const queued = Ter(terQUEUED);

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // ledgers in queue is 2 because of makeConfig
        initFee(env, 3, 2, 10, 200, 50);
        // Close an empty ledger to shrink queue from the flag-ledger
        // size to 2*3=6, independent of amendment count.
        env.close();
        static constexpr std::size_t kInitQueueMax = 6;
        checkMetrics(*this, env, 0, kInitQueueMax, 0, 3);

        // Create several accounts while the fee is cheap so they all apply.
        env.fund(drops(2000), noripple(alice));
        env.fund(XRP(500000), noripple(bob, charlie, daria));
        checkMetrics(*this, env, 0, kInitQueueMax, 4, 3);

        // Alice - price starts exploding: held
        env(noop(alice), Fee(11), queued);
        checkMetrics(*this, env, 1, kInitQueueMax, 4, 3);

        auto aliceSeq = env.seq(alice);
        auto bobSeq = env.seq(bob);
        auto charlieSeq = env.seq(charlie);

        // Alice - try to queue a second transaction, but leave a gap
        env(noop(alice), Seq(aliceSeq + 2), Fee(100), Ter(telCAN_NOT_QUEUE));
        checkMetrics(*this, env, 1, kInitQueueMax, 4, 3);

        // Alice - queue a second transaction. Yay!
        env(noop(alice), Seq(aliceSeq + 1), Fee(13), queued);
        checkMetrics(*this, env, 2, kInitQueueMax, 4, 3);

        // Alice - queue a third transaction. Yay.
        env(noop(alice), Seq(aliceSeq + 2), Fee(17), queued);
        checkMetrics(*this, env, 3, kInitQueueMax, 4, 3);

        // Bob - queue a transaction
        env(noop(bob), queued);
        checkMetrics(*this, env, 4, kInitQueueMax, 4, 3);

        // Bob - queue a second transaction
        env(noop(bob), Seq(bobSeq + 1), Fee(50), queued);
        checkMetrics(*this, env, 5, kInitQueueMax, 4, 3);

        // Charlie - queue a transaction, with a higher fee
        // than default
        env(noop(charlie), Fee(15), queued);
        checkMetrics(*this, env, 6, kInitQueueMax, 4, 3, 257);

        BEAST_EXPECT(env.seq(alice) == aliceSeq);
        BEAST_EXPECT(env.seq(bob) == bobSeq);
        BEAST_EXPECT(env.seq(charlie) == charlieSeq);

        env.close();
        // Verify that all of but one of the queued transactions
        // got applied.
        checkMetrics(*this, env, 1, 8, 5, 4);

        // Verify that the stuck transaction is Bob's second.
        // Even though it had a higher fee than Alice's and
        // Charlie's, it didn't get attempted until the fee escalated.
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
        BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
        BEAST_EXPECT(env.seq(charlie) == charlieSeq + 1);

        // Alice - fill up the queue
        std::int64_t aliceFee = 27;
        aliceSeq = env.seq(alice);
        auto const lastLedgerSeq = env.current()->header().seq + 2;
        for (auto i = 0; i < 7; i++)
        {
            env(noop(alice),
                Seq(aliceSeq),
                Json(jss::LastLedgerSequence, lastLedgerSeq + i),
                Fee(--aliceFee),
                queued);
            ++aliceSeq;
        }
        checkMetrics(*this, env, 8, 8, 5, 4, 513);
        {
            auto const& txQ = env.app().getTxQ();
            auto const aliceStat = txQ.getAccountTxs(alice.id());
            aliceFee = 27;
            auto const& baseFee = env.current()->fees().base;
            auto seq = env.seq(alice);
            BEAST_EXPECT(aliceStat.size() == 7);
            for (auto const& tx : aliceStat)
            {
                BEAST_EXPECT(tx.seqProxy.isSeq() && tx.seqProxy.value() == seq);
                BEAST_EXPECT(tx.feeLevel == toFeeLevel(XRPAmount(--aliceFee), baseFee));
                BEAST_EXPECT(tx.lastValid);
                BEAST_EXPECT(
                    (tx.consequences.fee() == drops(aliceFee) &&
                     tx.consequences.potentialSpend() == drops(0) &&
                     !tx.consequences.isBlocker()) ||
                    tx.seqProxy.value() == env.seq(alice) + 6);
                ++seq;
            }
        }

        // Alice attempts to add another item to the queue,
        // but you can't force your own earlier txn off the
        // queue.
        env(noop(alice),
            Seq(aliceSeq),
            Json(jss::LastLedgerSequence, lastLedgerSeq + 7),
            Fee(aliceFee),
            Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 8, 8, 5, 4, 513);

        // Charlie - try to add another item to the queue,
        // which fails because fee is lower than Alice's
        // queued average.
        env(noop(charlie), Fee(19), Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 8, 8, 5, 4, 513);

        // Charlie - add another item to the queue, which
        // causes Alice's last txn to drop
        env(noop(charlie), Fee(30), queued);
        checkMetrics(*this, env, 8, 8, 5, 4, 538);

        // Alice - now attempt to add one more to the queue,
        // which fails because the last tx was dropped, so
        // there is no complete chain.
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), Ter(telCAN_NOT_QUEUE));
        checkMetrics(*this, env, 8, 8, 5, 4, 538);

        // Alice wants this tx more than the dropped tx,
        // so resubmits with higher fee, but the queue
        // is full, and her account is the cheapest.
        env(noop(alice), Seq(aliceSeq - 1), Fee(aliceFee), Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 8, 8, 5, 4, 538);

        // Try to replace a middle item in the queue
        // without enough fee.
        aliceSeq = env.seq(alice) + 2;
        aliceFee = 29;
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), Ter(telCAN_NOT_QUEUE_FEE));
        checkMetrics(*this, env, 8, 8, 5, 4, 538);

        // Replace a middle item from the queue successfully
        ++aliceFee;
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), queued);
        checkMetrics(*this, env, 8, 8, 5, 4, 538);

        env.close();
        // Alice's transactions processed, along with
        // Charlie's, and the lost one is replayed and
        // added back to the queue.
        checkMetrics(*this, env, 4, 10, 6, 5);

        aliceSeq = env.seq(alice) + 1;

        // Try to replace that item with a transaction that will
        // bankrupt Alice. Fails, because an account can't have
        // more than the minimum reserve in flight before the
        // last queued transaction
        aliceFee = env.le(alice)->getFieldAmount(sfBalance).xrp().drops() - 62;
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 4, 10, 6, 5);

        // Try to spend more than Alice can afford with all the other txs.
        aliceSeq += 2;
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), Ter(terINSUF_FEE_B));
        checkMetrics(*this, env, 4, 10, 6, 5);

        // Replace the last queued item with a transaction that will
        // bankrupt Alice
        --aliceFee;
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), queued);
        checkMetrics(*this, env, 4, 10, 6, 5);

        // Alice - Attempt to queue a last transaction, but it
        // fails because the fee in flight is too high, before
        // the fee is checked against the balance
        aliceFee /= 5;
        ++aliceSeq;
        env(noop(alice), Seq(aliceSeq), Fee(aliceFee), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 4, 10, 6, 5);

        env.close();
        // All of Alice's transactions applied.
        checkMetrics(*this, env, 0, 12, 4, 6);

        env.close();
        checkMetrics(*this, env, 0, 12, 0, 6);

        // Alice is broke
        env.require(Balance(alice, XRP(0)));
        env(noop(alice), Ter(terINSUF_FEE_B));

        // Bob tries to queue up more than the single
        // account limit (10) txs.
        fillQueue(env, bob);
        bobSeq = env.seq(bob);
        checkMetrics(*this, env, 0, 12, 7, 6);
        for (int i = 0; i < 10; ++i)
            env(noop(bob), Seq(bobSeq + i), queued);
        checkMetrics(*this, env, 10, 12, 7, 6);
        // Bob hit the single account limit
        env(noop(bob), Seq(bobSeq + 10), Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 10, 12, 7, 6);
        // Bob can replace one of the earlier txs regardless
        // of the limit
        env(noop(bob), Seq(bobSeq + 5), Fee(20), queued);
        checkMetrics(*this, env, 10, 12, 7, 6);

        // Try to replace a middle item in the queue
        // with enough fee to bankrupt bob and make the
        // later transactions unable to pay their fees
        std::int64_t bobFee = env.le(bob)->getFieldAmount(sfBalance).xrp().drops() - ((9 * 10) - 1);
        env(noop(bob), Seq(bobSeq + 5), Fee(bobFee), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 10, 12, 7, 6);

        // Attempt to replace a middle item in the queue with enough fee
        // to bankrupt bob, and also to use fee averaging to clear out the
        // first six transactions.
        //
        // The attempt fails because the sum of bob's fees now exceeds the
        // (artificially lowered to 200 drops) account reserve.
        bobFee = env.le(bob)->getFieldAmount(sfBalance).xrp().drops() - (9 * 10);
        env(noop(bob), Seq(bobSeq + 5), Fee(bobFee), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 10, 12, 7, 6);

        // Close the ledger and verify that the queued transactions succeed
        // and bob has the right ending balance.
        env.close();
        checkMetrics(*this, env, 3, 14, 8, 7);
        env.close();
        checkMetrics(*this, env, 0, 16, 3, 8);
        env.require(Balance(bob, drops(499'999'999'750)));
    }

    void
    testTieBreaking()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("tie breaking");

        auto cfg = makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "4"}});
        cfg->fees.referenceFee = 10;
        Env env(*this, std::move(cfg));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const charlie = Account("charlie");
        auto const daria = Account("daria");
        auto const elmo = Account("elmo");
        auto const fred = Account("fred");
        auto const gwen = Account("gwen");
        auto const hank = Account("hank");

        auto const queued = Ter(terQUEUED);

        BEAST_EXPECT(env.current()->fees().base == 10);

        checkMetrics(*this, env, 0, std::nullopt, 0, 4);

        // Create several accounts while the fee is cheap so they all apply.
        env.fund(XRP(50000), noripple(alice, bob, charlie, daria));
        checkMetrics(*this, env, 0, std::nullopt, 4, 4);

        env.close();
        checkMetrics(*this, env, 0, 8, 0, 4);

        env.fund(XRP(50000), noripple(elmo, fred, gwen, hank));
        checkMetrics(*this, env, 0, 8, 4, 4);

        env.close();
        checkMetrics(*this, env, 0, 8, 0, 4);

        //////////////////////////////////////////////////////////////

        // Stuff the ledger and queue so we can verify that
        // stuff gets kicked out.
        env(noop(gwen));
        env(noop(hank));
        env(noop(gwen));
        env(noop(fred));
        env(noop(elmo));
        checkMetrics(*this, env, 0, 8, 5, 4);

        auto aliceSeq = env.seq(alice);
        auto bobSeq = env.seq(bob);
        auto charlieSeq = env.seq(charlie);
        auto dariaSeq = env.seq(daria);
        auto elmoSeq = env.seq(elmo);
        auto fredSeq = env.seq(fred);
        auto gwenSeq = env.seq(gwen);
        auto hankSeq = env.seq(hank);

        // This time, use identical fees.

        // All of these get into the queue, but one gets dropped when the
        // higher fee one is added later. Which one depends on ordering.
        env(noop(alice), Fee(15), queued);
        env(noop(bob), Fee(15), queued);
        env(noop(charlie), Fee(15), queued);
        env(noop(daria), Fee(15), queued);
        env(noop(elmo), Fee(15), queued);
        env(noop(fred), Fee(15), queued);
        env(noop(gwen), Fee(15), queued);
        env(noop(hank), Fee(15), queued);

        // Queue is full now. Minimum fee now reflects the
        // lowest fee in the queue.
        auto minFeeLevel = txFeeLevelByAccount(env, alice);
        checkMetrics(*this, env, 8, 8, 5, 4, minFeeLevel + 1);

        // Try to add another transaction with the default (low) fee,
        // it should fail because it can't replace the one already
        // there.
        env(noop(charlie), Ter(telCAN_NOT_QUEUE_FEE));

        // Add another transaction, with a higher fee,
        // Not high enough to get into the ledger, but high
        // enough to get into the queue (and kick somebody out)
        env(noop(charlie), Fee(100), Seq(charlieSeq + 1), queued);

        // Queue is still full.
        checkMetrics(*this, env, 8, 8, 5, 4, minFeeLevel + 1);

        // Six txs are processed out of the queue into the ledger,
        // leaving two txs. The dropped tx is retried from localTxs, and
        // put back into the queue.
        env.close();
        checkMetrics(*this, env, 3, 10, 6, 5);

        // This next test should remain unchanged regardless of
        // transaction ordering
        BEAST_EXPECT(
            aliceSeq + bobSeq + charlieSeq + dariaSeq + elmoSeq + fredSeq + gwenSeq + hankSeq + 6 ==
            env.seq(alice) + env.seq(bob) + env.seq(charlie) + env.seq(daria) + env.seq(elmo) +
                env.seq(fred) + env.seq(gwen) + env.seq(hank));
        // These tests may change if TxQ ordering is changed
        using namespace std::string_literals;
        BEAST_EXPECTS(
            aliceSeq == env.seq(alice),
            "alice: "s + std::to_string(aliceSeq) + ", " + std::to_string(env.seq(alice)));
        BEAST_EXPECTS(
            bobSeq + 1 == env.seq(bob),
            "bob: "s + std::to_string(bobSeq) + ", " + std::to_string(env.seq(bob)));
        BEAST_EXPECTS(
            charlieSeq + 2 == env.seq(charlie),
            "charlie: "s + std::to_string(charlieSeq) + ", " + std::to_string(env.seq(charlie)));
        BEAST_EXPECTS(
            dariaSeq == env.seq(daria),
            "daria: "s + std::to_string(dariaSeq) + ", " + std::to_string(env.seq(daria)));
        BEAST_EXPECTS(
            elmoSeq + 1 == env.seq(elmo),
            "elmo: "s + std::to_string(elmoSeq) + ", " + std::to_string(env.seq(elmo)));
        BEAST_EXPECTS(
            fredSeq == env.seq(fred),
            "fred: "s + std::to_string(fredSeq) + ", " + std::to_string(env.seq(fred)));
        BEAST_EXPECTS(
            gwenSeq + 1 == env.seq(gwen),
            "gwen: "s + std::to_string(gwenSeq) + ", " + std::to_string(env.seq(gwen)));
        BEAST_EXPECTS(
            hankSeq + 1 == env.seq(hank),
            "hank: "s + std::to_string(hankSeq) + ", " + std::to_string(env.seq(hank)));

        // Which sequences get incremented may change if TxQ ordering is
        // changed
        //++aliceSeq;
        ++bobSeq;
        ++(++charlieSeq);
        // ++dariaSeq;
        ++elmoSeq;
        // ++fredSeq;
        ++gwenSeq;
        ++hankSeq;

        auto const getTxsQueued = [&] {
            auto const txs = env.app().getTxQ().getTxs();
            std::map<AccountID, std::size_t> result;
            for (auto const& tx : txs)
            {
                ++result[tx.txn->at(sfAccount)];
            }
            return result;
        };
        auto qTxCount1 = getTxsQueued();
        BEAST_EXPECT(qTxCount1.size() <= 3);

        // Fill up the queue again
        env(noop(alice), Seq(aliceSeq + qTxCount1[alice.id()]++), Fee(15), queued);
        env(noop(bob), Seq(bobSeq + qTxCount1[bob.id()]++), Fee(15), queued);
        env(noop(charlie), Seq(charlieSeq + qTxCount1[charlie.id()]++), Fee(15), queued);
        env(noop(daria), Seq(dariaSeq + qTxCount1[daria.id()]++), Fee(15), queued);
        env(noop(elmo), Seq(elmoSeq + qTxCount1[elmo.id()]++), Fee(15), queued);
        env(noop(fred), Seq(fredSeq + qTxCount1[fred.id()]++), Fee(15), queued);
        env(noop(gwen), Seq(gwenSeq + qTxCount1[gwen.id()]++), Fee(15), queued);

        minFeeLevel = txFeeLevelByAccount(env, gwen) + 1;
        checkMetrics(*this, env, 10, 10, 6, 5, minFeeLevel);

        // Add another transaction, with a higher fee,
        // Not high enough to get into the ledger, but high
        // enough to get into the queue (and kick somebody out)
        env(noop(alice), Fee(100), Seq(aliceSeq + qTxCount1[alice.id()]++), queued);

        checkMetrics(*this, env, 10, 10, 6, 5, minFeeLevel);

        // Seven txs are processed out of the queue, leaving 3. One
        // dropped tx is retried from localTxs, and put back into the
        // queue.
        env.close();
        checkMetrics(*this, env, 4, 12, 7, 6);

        // Refresh the queue counts
        auto qTxCount2 = getTxsQueued();
        BEAST_EXPECT(qTxCount2.size() <= 4);

        // This next test should remain unchanged regardless of
        // transaction ordering
        BEAST_EXPECT(
            aliceSeq + bobSeq + charlieSeq + dariaSeq + elmoSeq + fredSeq + gwenSeq + hankSeq + 7 ==
            env.seq(alice) + env.seq(bob) + env.seq(charlie) + env.seq(daria) + env.seq(elmo) +
                env.seq(fred) + env.seq(gwen) + env.seq(hank));
        // These tests may change if TxQ ordering is changed
        BEAST_EXPECTS(
            aliceSeq + qTxCount1[alice.id()] - qTxCount2[alice.id()] == env.seq(alice),
            "alice: "s + std::to_string(aliceSeq) + ", " + std::to_string(env.seq(alice)));
        BEAST_EXPECTS(
            bobSeq + qTxCount1[bob.id()] - qTxCount2[bob.id()] == env.seq(bob),
            "bob: "s + std::to_string(bobSeq) + ", " + std::to_string(env.seq(bob)));
        BEAST_EXPECTS(
            charlieSeq + qTxCount1[charlie.id()] - qTxCount2[charlie.id()] == env.seq(charlie),
            "charlie: "s + std::to_string(charlieSeq) + ", " + std::to_string(env.seq(charlie)));
        BEAST_EXPECTS(
            dariaSeq + qTxCount1[daria.id()] - qTxCount2[daria.id()] == env.seq(daria),
            "daria: "s + std::to_string(dariaSeq) + ", " + std::to_string(env.seq(daria)));
        BEAST_EXPECTS(
            elmoSeq + qTxCount1[elmo.id()] - qTxCount2[elmo.id()] == env.seq(elmo),
            "elmo: "s + std::to_string(elmoSeq) + ", " + std::to_string(env.seq(elmo)));
        BEAST_EXPECTS(
            fredSeq + qTxCount1[fred.id()] - qTxCount2[fred.id()] == env.seq(fred),
            "fred: "s + std::to_string(fredSeq) + ", " + std::to_string(env.seq(fred)));
        BEAST_EXPECTS(
            gwenSeq + qTxCount1[gwen.id()] - qTxCount2[gwen.id()] == env.seq(gwen),
            "gwen: "s + std::to_string(gwenSeq) + ", " + std::to_string(env.seq(gwen)));
        BEAST_EXPECTS(
            hankSeq + qTxCount1[hank.id()] - qTxCount2[hank.id()] == env.seq(hank),
            "hank: "s + std::to_string(hankSeq) + ", " + std::to_string(env.seq(hank)));
    }

    void
    testAcctTxnID()
    {
        using namespace jtx;
        testcase("acct tx id");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "1"}}));

        auto const alice = Account("alice");

        checkMetrics(*this, env, 0, std::nullopt, 0, 1);

        env.fund(XRP(50000), noripple(alice));
        checkMetrics(*this, env, 0, std::nullopt, 1, 1);

        env(fset(alice, asfAccountTxnID));
        checkMetrics(*this, env, 0, std::nullopt, 2, 1);

        // Immediately after the fset, the sfAccountTxnID field
        // is still uninitialized, so preflight succeeds here,
        // and this txn fails because it can't be stored in the queue.
        env(noop(alice), Json(R"({"AccountTxnID": "0"})"), Ter(telCAN_NOT_QUEUE));

        checkMetrics(*this, env, 0, std::nullopt, 2, 1);
        env.close();
        // The failed transaction is retried from LocalTx
        // and succeeds.
        checkMetrics(*this, env, 0, 4, 1, 2);

        env(noop(alice));
        checkMetrics(*this, env, 0, 4, 2, 2);

        env(noop(alice), Json(R"({"AccountTxnID": "0"})"), Ter(tefWRONG_PRIOR));
    }

    void
    testMaximum()
    {
        using namespace jtx;
        using namespace std::string_literals;
        testcase("maximum tx");

        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kMinimumTxnInLedger, "5"},
                    {Keys::kTargetTxnInLedger, "4"},
                    {Keys::kMaximumTxnInLedger, "5"},
                }));
            auto const baseFee = env.current()->fees().base.drops();

            auto const alice = Account("alice");

            checkMetrics(*this, env, 0, std::nullopt, 0, 2);

            env.fund(XRP(50000), noripple(alice));
            checkMetrics(*this, env, 0, std::nullopt, 1, 2);

            FeeLevel64 medFeeLevel;
            for (int i = 0; i < 10; ++i)
            {
                auto const cost = openLedgerCost(env);
                // We know there's going to be 11 transactions in ledger
                // Need to fetch 5th transaction cost here to be able to
                // calculate median fee level.
                if (i == 4)
                {
                    double const feeMultiplier = static_cast<double>(cost.drops()) / baseFee;
                    medFeeLevel =
                        FeeLevel64{static_cast<uint64_t>(feeMultiplier * kBaseFeeLevel.fee())};
                }

                env(noop(alice), Fee(cost));
            }

            checkMetrics(*this, env, 0, std::nullopt, 11, 2);

            env.close();
            // If not for the maximum, the per ledger would be 11.
            // clang-format off
            checkMetrics(*this, env, 0, 10, 0, 5, kBaseFeeLevel.fee(), calcMedFeeLevel(medFeeLevel));
            // clang-format on
        }

        try
        {
            Env const env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedger, "200"},
                    {Keys::kMinimumTxnInLedgerStandalone, "200"},
                    {Keys::kTargetTxnInLedger, "4"},
                    {Keys::kMaximumTxnInLedger, "5"},
                }));
            // should throw
            fail();
        }
        catch (std::runtime_error const& e)
        {
            BEAST_EXPECT(
                e.what() ==
                "The minimum number of low-fee transactions allowed "
                "per ledger (minimum_txn_in_ledger) exceeds "
                "the maximum number of low-fee transactions allowed per "
                "ledger (maximum_txn_in_ledger)."s);
        }
        try
        {
            Env const env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedger, "200"},
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kTargetTxnInLedger, "4"},
                    {Keys::kMaximumTxnInLedger, "5"},
                }));
            // should throw
            fail();
        }
        catch (std::runtime_error const& e)
        {
            BEAST_EXPECT(
                e.what() ==
                "The minimum number of low-fee transactions allowed "
                "per ledger (minimum_txn_in_ledger) exceeds "
                "the maximum number of low-fee transactions allowed per "
                "ledger (maximum_txn_in_ledger)."s);
        }
        try
        {
            Env const env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedger, "2"},
                    {Keys::kMinimumTxnInLedgerStandalone, "200"},
                    {Keys::kTargetTxnInLedger, "4"},
                    {Keys::kMaximumTxnInLedger, "5"},
                }));
            // should throw
            fail();
        }
        catch (std::runtime_error const& e)
        {
            BEAST_EXPECT(
                e.what() ==
                "The minimum number of low-fee transactions allowed "
                "per ledger (minimum_txn_in_ledger_standalone) exceeds "
                "the maximum number of low-fee transactions allowed per "
                "ledger (maximum_txn_in_ledger)."s);
        }
    }

    void
    testUnexpectedBalanceChange()
    {
        using namespace jtx;
        testcase("unexpected balance change");

        Env env(
            *this,
            makeConfig(
                {{Keys::kMinimumTxnInLedgerStandalone, "3"}},
                {{Keys::kAccountReserve, "200"}, {Keys::kOwnerReserve, "50"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");

        auto const queued = Ter(terQUEUED);

        // ledgers in queue is 2 because of makeConfig
        auto const initQueueMax = initFee(env, 3, 2, 10, 200, 50);

        checkMetrics(*this, env, 0, initQueueMax, 0, 3);

        env.fund(drops(5000), noripple(alice));
        env.fund(XRP(50000), noripple(bob));
        checkMetrics(*this, env, 0, initQueueMax, 2, 3);
        auto const usd = bob["USD"];

        env(offer(alice, usd(5000), drops(5000)), Require(Owners(alice, 1)));
        checkMetrics(*this, env, 0, initQueueMax, 3, 3);

        env.close();
        checkMetrics(*this, env, 0, 6, 0, 3);

        // Fill up the ledger
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 6, 4, 3);

        // Queue up a couple of transactions, plus one
        // more expensive one.
        auto aliceSeq = env.seq(alice);
        env(noop(alice), Seq(aliceSeq++), queued);
        env(noop(alice), Seq(aliceSeq++), queued);
        env(noop(alice), Seq(aliceSeq++), queued);
        env(noop(alice), Fee(drops(1000)), Seq(aliceSeq), queued);
        checkMetrics(*this, env, 4, 6, 4, 3);

        // This offer should take Alice's offer
        // up to Alice's reserve.
        env(offer(bob, drops(5000), usd(5000)),
            Fee(openLedgerCost(env)),
            Require(Balance(alice, drops(250)), Owners(alice, 1), Lines(alice, 1)));
        checkMetrics(*this, env, 4, 6, 5, 3);

        // Try adding a new transaction.
        // Too many fees in flight.
        env(noop(alice), Fee(drops(200)), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 4, 6, 5, 3);

        // Close the ledger. All of Alice's transactions
        // take a fee, except the last one.
        env.close();
        checkMetrics(*this, env, 1, 10, 3, 5);
        env.require(Balance(alice, drops(250 - 30)));

        // Still can't add a new transaction for Alice,
        // no matter the fee.
        env(noop(alice), Fee(drops(200)), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 1, 10, 3, 5);

        /* At this point, Alice's transaction is indefinitely
            stuck in the queue. Eventually it will either
            expire, get forced off the end by more valuable
            transactions, get replaced by Alice, or Alice
            will get more XRP, and it'll process.
        */

        for (int i = 0; i < 9; ++i)
        {
            env.close();
            checkMetrics(*this, env, 1, 10, 0, 5);
        }

        // And Alice's transaction expires (via the retry limit,
        // not LastLedgerSequence).
        env.close();
        checkMetrics(*this, env, 0, 10, 0, 5);
    }

    void
    testBlockersSeq()
    {
        using namespace jtx;
        testcase("blockers sequence");

        auto const alice = Account("alice");
        auto bob = Account("bob");
        auto charlie = Account("charlie");
        auto daria = Account("daria");

        auto const queued = Ter(terQUEUED);

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        env.fund(XRP(50000), noripple(alice, bob));
        env.memoize(charlie);
        checkMetrics(*this, env, 0, std::nullopt, 2, 3);
        {
            // Cannot put a blocker in an account's queue if that queue
            // already holds two or more (non-blocker) entries.

            // Fill up the open ledger
            env(noop(alice));
            // Set a regular key just to clear the password spent flag
            env(regkey(alice, charlie));
            checkMetrics(*this, env, 0, std::nullopt, 4, 3);

            // Put two "normal" txs in the queue
            auto const aliceSeq = env.seq(alice);
            env(noop(alice), Seq(aliceSeq + 0), queued);
            env(noop(alice), Seq(aliceSeq + 1), queued);

            // Can't replace either queued transaction with a blocker
            env(fset(alice, asfAccountTxnID),
                Seq(aliceSeq + 0),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            env(regkey(alice, bob),
                Seq(aliceSeq + 1),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            // Can't append a blocker to the queue.
            env(signers(alice, 2, {{bob}, {charlie}, {daria}}),
                Seq(aliceSeq + 2),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            // Other accounts are not affected
            env(noop(bob), queued);
            checkMetrics(*this, env, 3, std::nullopt, 4, 3);

            // Drain the queue.
            env.close();
            checkMetrics(*this, env, 0, 8, 4, 4);
        }
        {
            // Replace a lone non-blocking tx with a blocker.

            // Fill up the open ledger and put just one entry in the TxQ.
            env(noop(alice));

            auto const aliceSeq = env.seq(alice);
            env(noop(alice), Seq(aliceSeq + 0), queued);

            // Since there's only one entry in the queue we can replace
            // that entry with a blocker.
            env(regkey(alice, bob), Seq(aliceSeq + 0), Fee(baseFee * 2), queued);

            // Now that there's a blocker in the queue we can't append to
            // the queue.
            env(noop(alice), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BLOCKED));

            // Other accounts are unaffected.
            env(noop(bob), queued);

            // We can replace the blocker with a different blocker.
            env(signers(alice, 2, {{bob}, {charlie}, {daria}}),
                Seq(aliceSeq + 0),
                Fee(baseFee * 2.6),
                queued);

            // Prove that the queue is still blocked.
            env(noop(alice), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BLOCKED));

            // We can replace the blocker with a non-blocker.  Then we can
            // successfully append to the queue.
            env(noop(alice), Seq(aliceSeq + 0), Fee(baseFee * 3.3), queued);
            env(noop(alice), Seq(aliceSeq + 1), queued);

            // Drain the queue.
            env.close();
            checkMetrics(*this, env, 0, 10, 3, 5);
        }
        {
            // Put a blocker in an empty queue.

            // Fill up the open ledger and put a blocker as Alice's first
            // entry in the (empty) TxQ.
            env(noop(alice));
            env(noop(alice));
            env(noop(alice));

            auto const aliceSeq = env.seq(alice);
            env(fset(alice, asfAccountTxnID), Seq(aliceSeq + 0), queued);

            // Since there's a blocker in the queue we can't append to
            // the queue.
            env(noop(alice), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BLOCKED));

            // Other accounts are unaffected.
            env(noop(bob), queued);

            // We can replace the blocker with a non-blocker.  Then we can
            // successfully append to the queue.
            env(noop(alice), Seq(aliceSeq + 0), Fee(baseFee * 2), queued);
            env(noop(alice), Seq(aliceSeq + 1), queued);

            // Drain the queue.
            env.close();
            checkMetrics(*this, env, 0, 12, 3, 6);
        }
    }

    void
    testBlockersTicket()
    {
        using namespace jtx;
        testcase("blockers ticket");

        auto const alice = Account("alice");
        auto bob = Account("bob");
        auto charlie = Account("charlie");
        auto daria = Account("daria");

        auto const queued = Ter(terQUEUED);

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        env.fund(XRP(50000), noripple(alice, bob));
        env.memoize(charlie);

        checkMetrics(*this, env, 0, std::nullopt, 2, 3);

        std::uint32_t tkt{env.seq(alice) + 1};
        {
            // Cannot put a blocker in an account's queue if that queue
            // already holds two or more (non-blocker) entries.

            // Fill up the open ledger
            env(ticket::create(alice, 250), Seq(tkt - 1));
            // Set a regular key just to clear the password spent flag
            env(regkey(alice, charlie));
            checkMetrics(*this, env, 0, std::nullopt, 4, 3);

            // Put two "normal" txs in the queue
            auto const aliceSeq = env.seq(alice);
            env(noop(alice), ticket::Use(tkt + 2), queued);
            env(noop(alice), ticket::Use(tkt + 1), queued);

            // Can't replace either queued transaction with a blocker
            env(fset(alice, asfAccountTxnID),
                ticket::Use(tkt + 1),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            env(regkey(alice, bob),
                ticket::Use(tkt + 2),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            // Can't append a blocker to the queue.
            env(signers(alice, 2, {{bob}, {charlie}, {daria}}),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            env(signers(alice, 2, {{bob}, {charlie}, {daria}}),
                ticket::Use(tkt + 0),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            // Other accounts are not affected
            env(noop(bob), queued);
            checkMetrics(*this, env, 3, std::nullopt, 4, 3);

            // Drain the queue and local transactions.
            env.close();
            checkMetrics(*this, env, 0, 8, 5, 4);

            // Show that the local transactions have flushed through as well.
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
            env(noop(alice), ticket::Use(tkt + 0), Ter(tefNO_TICKET));
            env(noop(alice), ticket::Use(tkt + 1), Ter(tefNO_TICKET));
            env(noop(alice), ticket::Use(tkt + 2), Ter(tefNO_TICKET));
            tkt += 3;
        }
        {
            // Replace a lone non-blocking tx with a blocker.

            // Put just one entry in the TxQ.
            auto const aliceSeq = env.seq(alice);
            env(noop(alice), ticket::Use(tkt + 0), queued);

            // Since there's an entry in the queue we cannot append a
            // blocker to the account's queue.
            env(regkey(alice, bob), Fee(baseFee * 2), Ter(telCAN_NOT_QUEUE_BLOCKS));
            env(regkey(alice, bob),
                ticket::Use(tkt + 1),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE_BLOCKS));

            // However we can _replace_ that lone entry with a blocker.
            env(regkey(alice, bob), ticket::Use(tkt + 0), Fee(baseFee * 2), queued);

            // Now that there's a blocker in the queue we can't append to
            // the queue.
            env(noop(alice), Ter(telCAN_NOT_QUEUE_BLOCKED));
            env(noop(alice), ticket::Use(tkt + 1), Ter(telCAN_NOT_QUEUE_BLOCKED));

            // Other accounts are unaffected.
            env(noop(bob), queued);

            // We can replace the blocker with a different blocker.
            env(signers(alice, 2, {{bob}, {charlie}, {daria}}),
                ticket::Use(tkt + 0),
                Fee(baseFee * 2.6),
                queued);

            // Prove that the queue is still blocked.
            env(noop(alice), Ter(telCAN_NOT_QUEUE_BLOCKED));
            env(noop(alice), ticket::Use(tkt + 1), Ter(telCAN_NOT_QUEUE_BLOCKED));

            // We can replace the blocker with a non-blocker.  Then we can
            // successfully append to the queue.
            env(noop(alice), ticket::Use(tkt + 0), Fee(baseFee * 3.3), queued);
            env(noop(alice), ticket::Use(tkt + 1), queued);
            env(noop(alice), Seq(aliceSeq), queued);

            // Drain the queue.
            env.close();
            checkMetrics(*this, env, 0, 10, 4, 5);

            // Show that the local transactions have flushed through as well.
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
            env(noop(alice), ticket::Use(tkt + 0), Ter(tefNO_TICKET));
            env(noop(alice), ticket::Use(tkt + 1), Ter(tefNO_TICKET));
            tkt += 2;
        }
        {
            // Put a blocker in an empty queue.

            // Fill up the open ledger and put a blocker as Alice's first
            // entry in the (empty) TxQ.
            env(noop(alice));
            env(noop(alice));

            env(fset(alice, asfAccountTxnID), ticket::Use(tkt + 2), queued);

            // Since there's a blocker in the queue we can't append to
            // the queue.
            env(noop(alice), ticket::Use(tkt + 1), Ter(telCAN_NOT_QUEUE_BLOCKED));

            // Other accounts are unaffected.
            env(noop(bob), queued);

            // We can replace the blocker with a non-blocker.  Then we can
            // successfully append to the queue.
            env(noop(alice), ticket::Use(tkt + 2), Fee(baseFee * 2), queued);
            env(noop(alice), ticket::Use(tkt + 1), queued);

            // Drain the queue.
            env.close();
            checkMetrics(*this, env, 0, 12, 3, 6);
        }
    }

    void
    testInFlightBalance()
    {
        using namespace jtx;
        testcase("In-flight balance checks");

        Env env(
            *this,
            makeConfig(
                {{Keys::kMinimumTxnInLedgerStandalone, "3"}},
                {{Keys::kAccountReserve, "200"}, {Keys::kOwnerReserve, "50"}}));

        auto const alice = Account("alice");
        auto const charlie = Account("charlie");
        auto const gw = Account("gw");

        auto const queued = Ter(terQUEUED);

        // Set the fee reserves _really_ low so transactions with fees
        // in the ballpark of the reserves can be queued. With default
        // reserves, a couple hundred transactions would have to be
        // queued before the open ledger fee approached the reserve,
        // which would unnecessarily slow down this test.
        // ledgers in queue is 2 because of makeConfig
        auto const initQueueMax = initFee(env, 3, 2, 10, 200, 50);

        auto limit = 3;

        checkMetrics(*this, env, 0, initQueueMax, 0, limit);

        env.fund(XRP(50000), noripple(alice, charlie), gw);
        checkMetrics(*this, env, 0, initQueueMax, limit + 1, limit);

        auto const usd = gw["USD"];
        auto const bux = gw["BUX"];

        //////////////////////////////////////////
        // Offer with high XRP out and low fee doesn't block
        auto aliceSeq = env.seq(alice);
        auto aliceBal = env.balance(alice);

        env.require(Balance(alice, XRP(50000)), Owners(alice, 0));

        // If this offer crosses, all of alice's
        // XRP will be taken (except the reserve).
        env(offer(alice, bux(5000), XRP(50000)), queued);
        checkMetrics(*this, env, 1, initQueueMax, limit + 1, limit);

        // But because the reserve is protected, another
        // transaction will be allowed to queue
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, initQueueMax, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // But once we close the ledger, we find alice
        // has plenty of XRP, because the offer didn't
        // cross (of course).
        env.require(Balance(alice, aliceBal - drops(20)), Owners(alice, 1));
        // cancel the offer
        env(offerCancel(alice, aliceSeq));

        //////////////////////////////////////////
        // Offer with high XRP out and high total fee blocks later txs
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);
        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);

        env.require(Owners(alice, 0));

        // Alice creates an offer with a fee of half the reserve
        env(offer(alice, bux(5000), XRP(50000)), Fee(drops(100)), queued);
        checkMetrics(*this, env, 1, limit * 2, limit + 1, limit);

        // Alice creates another offer with a fee
        // that brings the total to just shy of the reserve
        env(noop(alice), Fee(drops(99)), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        // So even a noop will look like alice
        // doesn't have the balance to pay the fee
        env(noop(alice), Fee(drops(51)), Seq(aliceSeq + 2), Ter(terINSUF_FEE_B));
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 3, limit);

        // But once we close the ledger, we find alice
        // has plenty of XRP, because the offer didn't
        // cross (of course).
        env.require(Balance(alice, aliceBal - drops(250)), Owners(alice, 1));
        // cancel the offer
        env(offerCancel(alice, aliceSeq));

        //////////////////////////////////////////
        // Offer with high XRP out and super high fee blocks later txs
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);
        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);

        env.require(Owners(alice, 0));

        // Alice creates an offer with a fee larger than the reserve
        // This one can queue because it's the first in the queue for alice
        env(offer(alice, bux(5000), XRP(50000)), Fee(drops(300)), queued);
        checkMetrics(*this, env, 1, limit * 2, limit + 1, limit);

        // So even a noop will look like alice
        // doesn't have the balance to pay the fee
        env(noop(alice), Fee(drops(51)), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BALANCE));
        checkMetrics(*this, env, 1, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // But once we close the ledger, we find alice
        // has plenty of XRP, because the offer didn't
        // cross (of course).
        env.require(Balance(alice, aliceBal - drops(351)), Owners(alice, 1));
        // cancel the offer
        env(offerCancel(alice, aliceSeq));

        //////////////////////////////////////////
        // Offer with low XRP out allows later txs
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);
        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);

        // If this offer crosses, just a bit
        // of alice's XRP will be taken.
        env(offer(alice, bux(50), XRP(500)), queued);

        // And later transactions are just fine
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // But once we close the ledger, we find alice
        // has plenty of XRP, because the offer didn't
        // cross (of course).
        env.require(Balance(alice, aliceBal - drops(20)), Owners(alice, 1));
        // cancel the offer
        env(offerCancel(alice, aliceSeq));

        //////////////////////////////////////////
        // Large XRP payment doesn't block later txs
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);

        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);

        // If this payment succeeds, alice will
        // send her entire balance to charlie
        // (minus the reserve).
        env(pay(alice, charlie, XRP(50000)), queued);

        // But because the reserve is protected, another
        // transaction will be allowed to queue
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // But once we close the ledger, we find alice
        // still has most of her balance, because the
        // payment was unfunded!
        env.require(Balance(alice, aliceBal - drops(20)), Owners(alice, 0));

        //////////////////////////////////////////
        // Small XRP payment allows later txs
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);

        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);

        // If this payment succeeds, alice will
        // send just a bit of balance to charlie
        env(pay(alice, charlie, XRP(500)), queued);

        // And later transactions are just fine
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // The payment succeeds
        env.require(Balance(alice, aliceBal - XRP(500) - drops(20)), Owners(alice, 0));

        //////////////////////////////////////////
        // Large IOU payment allows later txs
        auto const amount = usd(500000);
        env(trust(alice, usd(50000000)));
        env(trust(charlie, usd(50000000)));
        checkMetrics(*this, env, 0, limit * 2, 4, limit);
        // Close so we don't have to deal
        // with tx ordering in consensus.
        env.close();

        env(pay(gw, alice, amount));
        checkMetrics(*this, env, 0, limit * 2, 1, limit);
        // Close so we don't have to deal
        // with tx ordering in consensus.
        env.close();

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);

        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);
        auto const aliceUSD = env.balance(alice, usd);

        // If this payment succeeds, alice will
        // send her entire USD balance to charlie.
        env(pay(alice, charlie, amount), queued);

        // But that's fine, because it doesn't affect
        // alice's XRP balance (other than the fee, of course).
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // So once we close the ledger, alice has her
        // XRP balance, but her USD balance went to charlie.
        env.require(
            Balance(alice, aliceBal - drops(20)),
            Balance(alice, usd(0)),
            Balance(charlie, aliceUSD),
            Owners(alice, 1),
            Owners(charlie, 1));

        //////////////////////////////////////////
        // Large XRP to IOU payment doesn't block later txs.

        env(offer(gw, XRP(500000), usd(50000)));
        // Close so we don't have to deal
        // with tx ordering in consensus.
        env.close();

        fillQueue(env, charlie);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);

        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);
        auto charlieUSD = env.balance(charlie, usd);

        // If this payment succeeds, and uses the
        // entire sendMax, alice will send her
        // entire XRP balance to charlie in the
        // form of USD.
        BEAST_EXPECT(XRP(60000) > aliceBal);
        env(pay(alice, charlie, usd(1000)), Sendmax(XRP(60000)), queued);

        // But because the reserve is protected, another
        // transaction will be allowed to queue
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // So once we close the ledger, alice sent a payment
        // to charlie using only a portion of her XRP balance
        env.require(
            Balance(alice, aliceBal - XRP(10000) - drops(20)),
            Balance(alice, usd(0)),
            Balance(charlie, charlieUSD + usd(1000)),
            Owners(alice, 1),
            Owners(charlie, 1));

        //////////////////////////////////////////
        // Small XRP to IOU payment allows later txs.

        fillQueue(env, charlie);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);

        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);
        charlieUSD = env.balance(charlie, usd);

        // If this payment succeeds, and uses the
        // entire sendMax, alice will only send
        // a portion of her XRP balance to charlie
        // in the form of USD.
        BEAST_EXPECT(aliceBal > XRP(6001));
        env(pay(alice, charlie, usd(500)), Sendmax(XRP(6000)), queued);

        // And later transactions are just fine
        env(noop(alice), Seq(aliceSeq + 1), queued);
        checkMetrics(*this, env, 2, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 2, limit);

        // So once we close the ledger, alice sent a payment
        // to charlie using only a portion of her XRP balance
        env.require(
            Balance(alice, aliceBal - XRP(5000) - drops(20)),
            Balance(alice, usd(0)),
            Balance(charlie, charlieUSD + usd(500)),
            Owners(alice, 1),
            Owners(charlie, 1));

        //////////////////////////////////////////
        // Edge case: what happens if the balance is below the reserve?
        env(noop(alice), Fee(env.balance(alice) - drops(30)));
        env.close();

        fillQueue(env, charlie);
        checkMetrics(*this, env, 0, limit * 2, limit + 1, limit);

        aliceSeq = env.seq(alice);
        aliceBal = env.balance(alice);
        BEAST_EXPECT(aliceBal == drops(30));

        env(noop(alice), Fee(drops(25)), queued);
        env(noop(alice), Seq(aliceSeq + 1), Ter(terINSUF_FEE_B));
        BEAST_EXPECT(env.balance(alice) == drops(30));

        checkMetrics(*this, env, 1, limit * 2, limit + 1, limit);

        env.close();
        ++limit;
        checkMetrics(*this, env, 0, limit * 2, 1, limit);
        BEAST_EXPECT(env.balance(alice) == drops(5));
    }

    void
    testSponsorTxCannotQueue()
    {
        using namespace jtx;
        testcase("disallow sponsored transaction from being queued");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));

        auto const sponsor = Account("sponsor");
        auto const sponsee = Account("sponsee");
        auto const filler = Account("filler");

        env.fund(XRP(50000), noripple(sponsor, sponsee));
        env.close();
        env.fund(XRP(50000), noripple(filler));
        env.close();

        fillQueue(env, filler);
        checkMetrics(*this, env, 0, 6, 4, 3);

        // Sponsored transactions are not allowed to be queued.
        env(noop(sponsee),
            sponsor::As(sponsor, spfSponsorFee),
            Sig(sfSponsorSignature, sponsor),
            Ter(telCAN_NOT_QUEUE));
        checkMetrics(*this, env, 0, 6, 4, 3);

        // Sponsored transactions may still apply directly if they pay the
        // open ledger fee. They just cannot be held in the queue.
        env(noop(sponsee),
            sponsor::As(sponsor, spfSponsorFee),
            Sig(sfSponsorSignature, sponsor),
            Fee(openLedgerCost(env)),
            Ter(tesSUCCESS));
        checkMetrics(*this, env, 0, 6, 5, 3);
    }

    void
    testDelegateTxCannotQueue()
    {
        using namespace jtx;
        testcase("disallow delegate transaction from being queued");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");

        env.fund(XRP(50000), alice, bob);
        env.close();
        env.fund(XRP(50000), carol);
        env.close();

        env(delegate::set(alice, bob, {"Payment"}));
        env.close();

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 8, 5, 4);

        // Delegated transactions are not allowed to be queued.
        env(pay(alice, carol, drops(1)), delegate::As(bob), Ter(telCAN_NOT_QUEUE));
        checkMetrics(*this, env, 0, 8, 5, 4);

        // Delegated transactions may still apply directly if they pay the
        // open ledger fee. They just cannot be held in the queue.
        env(pay(alice, carol, drops(1)),
            delegate::As(bob),
            Fee(openLedgerCost(env)),
            Ter(tesSUCCESS));
        checkMetrics(*this, env, 0, 8, 6, 4);
    }

    void
    testConsequences()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("consequences");

        Env env(*this);
        auto const alice = Account("alice");
        env.memoize(alice);
        env.memoize("bob");
        env.memoize("carol");
        {
            auto const jtx = env.jt(offerCancel(alice, 3), Seq(5), Fee(10));
            auto const pf =
                preflight(env.app(), env.current()->rules(), *jtx.stx, TapNone, env.journal);
            BEAST_EXPECT(isTesSuccess(pf.ter));
            BEAST_EXPECT(!pf.consequences.isBlocker());
            BEAST_EXPECT(pf.consequences.fee() == drops(10));
            BEAST_EXPECT(pf.consequences.potentialSpend() == XRP(0));
        }

        {
            auto const usd = alice["USD"];

            auto const jtx = env.jt(trust("carol", usd(50000000)), Seq(1), Fee(10));
            auto const pf =
                preflight(env.app(), env.current()->rules(), *jtx.stx, TapNone, env.journal);
            BEAST_EXPECT(isTesSuccess(pf.ter));
            BEAST_EXPECT(!pf.consequences.isBlocker());
            BEAST_EXPECT(pf.consequences.fee() == drops(10));
            BEAST_EXPECT(pf.consequences.potentialSpend() == XRP(0));
        }

        {
            auto const jtx = env.jt(ticket::create(alice, 1), Seq(1), Fee(10));
            auto const pf =
                preflight(env.app(), env.current()->rules(), *jtx.stx, TapNone, env.journal);
            BEAST_EXPECT(isTesSuccess(pf.ter));
            BEAST_EXPECT(!pf.consequences.isBlocker());
            BEAST_EXPECT(pf.consequences.fee() == drops(10));
            BEAST_EXPECT(pf.consequences.potentialSpend() == XRP(0));
        }
    }

    void
    testAcctInQueueButEmpty()
    {
        // It is possible for an account to be present in the queue but have
        // no queued transactions.  This has been the source of at least one
        // bug where an insufficiently informed developer assumed that if an
        // account was present in the queue then it also had at least one
        // queued transaction.
        //
        // This test does touch testing to verify that, at least, that bug
        // is addressed.
        using namespace jtx;
        testcase("acct in queue but empty");

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const charlie = Account("charlie");

        auto const queued = Ter(terQUEUED);

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));
        auto const baseFee = env.current()->fees().base.drops();

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // Fund accounts while the fee is cheap so they all apply.
        env.fund(XRP(50000), noripple(alice, bob, charlie));
        checkMetrics(*this, env, 0, std::nullopt, 3, 3);

        // Alice - no fee change yet
        env(noop(alice));
        checkMetrics(*this, env, 0, std::nullopt, 4, 3);

        // Bob with really high fee - applies
        env(noop(bob), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 0, std::nullopt, 5, 3);

        // Charlie with low fee: queued
        env(noop(charlie), Fee(baseFee * 100), queued);
        checkMetrics(*this, env, 1, std::nullopt, 5, 3);

        env.close();
        // Verify that the queued transaction was applied
        checkMetrics(*this, env, 0, 10, 1, 5);

        /////////////////////////////////////////////////////////////////

        // Stuff the ledger and queue so we can verify that
        // stuff gets kicked out.
        env(noop(bob), Fee(baseFee * 100));
        env(noop(bob), Fee(baseFee * 100));
        env(noop(bob), Fee(baseFee * 100));
        env(noop(bob), Fee(baseFee * 100));
        env(noop(bob), Fee(baseFee * 100));
        checkMetrics(*this, env, 0, 10, 6, 5);

        // Use explicit fees so we can control which txn
        // will get dropped
        // This one gets into the queue, but gets dropped when the
        // higher fee one is added later.
        std::uint32_t const charlieSeq{env.seq(charlie)};
        env(noop(charlie), Fee(baseFee * 1.5), Seq(charlieSeq), queued);
        auto const expectedFeeLevel = txFeeLevelByAccount(env, charlie);

        // These stay in the queue.
        std::uint32_t aliceSeq{env.seq(alice)};
        std::uint32_t bobSeq{env.seq(bob)};

        env(noop(alice), Fee(baseFee * 1.6), Seq(aliceSeq++), queued);
        env(noop(bob), Fee(baseFee * 1.6), Seq(bobSeq++), queued);
        env(noop(alice), Fee(baseFee * 1.7), Seq(aliceSeq++), queued);
        env(noop(bob), Fee(baseFee * 1.7), Seq(bobSeq++), queued);
        env(noop(alice), Fee(baseFee * 1.8), Seq(aliceSeq++), queued);
        env(noop(bob), Fee(baseFee * 1.9), Seq(bobSeq++), queued);
        env(noop(alice), Fee(baseFee * 2), Seq(aliceSeq++), queued);
        env(noop(bob), Fee(baseFee * 2), Seq(bobSeq++), queued);
        env(noop(alice), Fee(baseFee * 2.1), Seq(aliceSeq++), queued);

        // Queue is full now.
        checkMetrics(*this, env, 10, 10, 6, 5, expectedFeeLevel + 1);

        // Try to add another transaction with the default (low) fee,
        // it should fail because the queue is full.
        env(noop(alice), Seq(aliceSeq++), Ter(telCAN_NOT_QUEUE_FULL));

        // Add another transaction, with a higher fee,
        // not high enough to get into the ledger, but high
        // enough to get into the queue (and kick Charlie's out)
        env(noop(bob), Fee(baseFee * 2.2), Seq(bobSeq++), queued);

        /////////////////////////////////////////////////////////

        // That was the setup for the actual test :-).  Now make
        // sure we get the right results if we try to add a
        // transaction for Charlie (who's in the queue, but has no queued
        // transactions) with the wrong sequence numbers.
        //
        // Charlie is paying a high enough fee to go straight into the
        // ledger in order to get into the vicinity of an assert which
        // should no longer fire :-).
        env(noop(charlie), Fee(baseFee * 800), Seq(charlieSeq - 1), Ter(tefPAST_SEQ));
        env(noop(charlie), Fee(baseFee * 800), Seq(charlieSeq + 1), Ter(terPRE_SEQ));
        env(noop(charlie), Fee(baseFee * 800), Seq(charlieSeq), Ter(tesSUCCESS));
    }

    void
    testRPC()
    {
        using namespace jtx;
        testcase("rpc");

        Env env(*this);

        auto fee = env.rpc("fee");

        if (BEAST_EXPECT(fee.isMember(jss::result)) &&
            BEAST_EXPECT(!rpc::containsError(fee[jss::result])))
        {
            auto const& result = fee[jss::result];
            BEAST_EXPECT(
                result.isMember(jss::ledger_current_index) &&
                result[jss::ledger_current_index] == 3);
            BEAST_EXPECT(result.isMember(jss::current_ledger_size));
            BEAST_EXPECT(result.isMember(jss::current_queue_size));
            BEAST_EXPECT(result.isMember(jss::expected_ledger_size));
            BEAST_EXPECT(!result.isMember(jss::max_queue_size));
            BEAST_EXPECT(result.isMember(jss::drops));
            auto const& drops = result[jss::drops];
            BEAST_EXPECT(drops.isMember(jss::base_fee));
            BEAST_EXPECT(drops.isMember(jss::median_fee));
            BEAST_EXPECT(drops.isMember(jss::minimum_fee));
            BEAST_EXPECT(drops.isMember(jss::open_ledger_fee));
            BEAST_EXPECT(result.isMember(jss::levels));
            auto const& levels = result[jss::levels];
            BEAST_EXPECT(levels.isMember(jss::median_level));
            BEAST_EXPECT(levels.isMember(jss::minimum_level));
            BEAST_EXPECT(levels.isMember(jss::open_ledger_level));
            BEAST_EXPECT(levels.isMember(jss::reference_level));
        }

        env.close();

        fee = env.rpc("fee");

        if (BEAST_EXPECT(fee.isMember(jss::result)) &&
            BEAST_EXPECT(!rpc::containsError(fee[jss::result])))
        {
            auto const& result = fee[jss::result];
            BEAST_EXPECT(
                result.isMember(jss::ledger_current_index) &&
                result[jss::ledger_current_index] == 4);
            BEAST_EXPECT(result.isMember(jss::current_ledger_size));
            BEAST_EXPECT(result.isMember(jss::current_queue_size));
            BEAST_EXPECT(result.isMember(jss::expected_ledger_size));
            BEAST_EXPECT(result.isMember(jss::max_queue_size));
            auto const& drops = result[jss::drops];
            BEAST_EXPECT(drops.isMember(jss::base_fee));
            BEAST_EXPECT(drops.isMember(jss::median_fee));
            BEAST_EXPECT(drops.isMember(jss::minimum_fee));
            BEAST_EXPECT(drops.isMember(jss::open_ledger_fee));
            BEAST_EXPECT(result.isMember(jss::levels));
            auto const& levels = result[jss::levels];
            BEAST_EXPECT(levels.isMember(jss::median_level));
            BEAST_EXPECT(levels.isMember(jss::minimum_level));
            BEAST_EXPECT(levels.isMember(jss::open_ledger_level));
            BEAST_EXPECT(levels.isMember(jss::reference_level));
        }
    }

    void
    testExpirationReplacement()
    {
        /* This test is based on a reported regression where a
            replacement candidate transaction found the tx it was trying
            to replace did not have `consequences` set

            Hypothesis: The queue had '22 through '25. At some point(s),
            both the original '22 and '23 expired and were removed from
            the queue. A second '22 was submitted, and the multi-tx logic
            did not kick in, because it matched the account's sequence
            number (a_seq == t_seq). The third '22 was submitted and found
            the '22 in the queue did not have consequences.
        */
        using namespace jtx;
        testcase("expiration replacement");

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "1"},
                {Keys::kLedgersInQueue, "10"},
                {Keys::kMaximumTxnPerAccount, "20"},
            }));

        auto const baseFee = env.current()->fees().base.drops();

        // Alice will recreate the scenario. Bob will block.
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        env.fund(XRP(500000), noripple(alice, bob));
        checkMetrics(*this, env, 0, std::nullopt, 2, 1);

        auto const aliceSeq = env.seq(alice);
        BEAST_EXPECT(env.current()->header().seq == 3);
        env(noop(alice), Seq(aliceSeq), LastLedgerSeq(5), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 1), LastLedgerSeq(5), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 2), LastLedgerSeq(10), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 3), LastLedgerSeq(11), Ter(terQUEUED));
        checkMetrics(*this, env, 4, std::nullopt, 2, 1);
        auto const bobSeq = env.seq(bob);
        // Ledger 4 gets 3,
        // Ledger 5 gets 4,
        // Ledger 6 gets 5.
        for (int i = 0; i < 3 + 4 + 5; ++i)
        {
            env(noop(bob), Seq(bobSeq + i), Fee(baseFee * 20), Ter(terQUEUED));
        }
        checkMetrics(*this, env, 4 + 3 + 4 + 5, std::nullopt, 2, 1);
        // Close ledger 3
        env.close();
        checkMetrics(*this, env, 4 + 4 + 5, 20, 3, 2);
        // Close ledger 4
        env.close();
        checkMetrics(*this, env, 4 + 5, 30, 4, 3);
        // Close ledger 5
        env.close();
        // Alice's first two txs expired.
        checkMetrics(*this, env, 2, 40, 5, 4);

        // Because aliceSeq is missing, aliceSeq + 1 fails
        env(noop(alice), Seq(aliceSeq + 1), Ter(terPRE_SEQ));

        // Cannot fill the gap with a blocker since Alice's queue is not empty.
        env(fset(alice, asfAccountTxnID), Seq(aliceSeq), Ter(telCAN_NOT_QUEUE_BLOCKS));
        checkMetrics(*this, env, 2, 40, 5, 4);

        // However we can fill the gap with a non-blocker.
        env(noop(alice), Seq(aliceSeq), Fee(baseFee * 2), Ter(terQUEUED));
        checkMetrics(*this, env, 3, 40, 5, 4);

        // Attempt to queue up a new aliceSeq + 1 tx that's a blocker.
        env(fset(alice, asfAccountTxnID), Seq(aliceSeq + 1), Ter(telCAN_NOT_QUEUE_BLOCKS));
        checkMetrics(*this, env, 3, 40, 5, 4);

        // Queue up a non-blocker replacement for aliceSeq + 1.
        env(noop(alice), Seq(aliceSeq + 1), Fee(baseFee * 2), Ter(terQUEUED));
        checkMetrics(*this, env, 4, 40, 5, 4);

        // Close ledger 6
        env.close();
        // We expect that all of alice's queued tx's got into
        // the open ledger.
        checkMetrics(*this, env, 0, 50, 4, 5);
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 4);
    }

    void
    testFullQueueGapFill()
    {
        // This test focuses on which gaps in queued transactions are
        // allowed to be filled even when the account's queue is full.

        // NOTE: This test is fragile and dependent on ordering of
        // transactions, which is affected by the closed/validated
        // ledger hash. This test may need to be edited if changes
        // are made that impact the ledger hash.
        // TODO: future-proof this test.
        using namespace jtx;
        testcase("full queue gap handling");

        auto cfg = makeConfig({
            {Keys::kMinimumTxnInLedgerStandalone, "1"},
            {Keys::kLedgersInQueue, "10"},
            {Keys::kMaximumTxnPerAccount, "11"},
        });
        cfg->fees.referenceFee = 10;
        Env env(*this, std::move(cfg));

        auto const baseFee = env.current()->fees().base.drops();

        // Alice will have the gaps.  Bob will keep the queue busy with
        // high fee transactions so alice's transactions can expire to leave
        // gaps.
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        env.fund(XRP(500000), noripple(alice, bob));
        checkMetrics(*this, env, 0, std::nullopt, 2, 1);

        auto const aliceSeq = env.seq(alice);
        BEAST_EXPECT(env.current()->header().seq == 3);

        // Start by procuring tickets for alice to use to keep her queue full
        // without affecting the sequence gap that will appear later.
        env(ticket::create(alice, 11), Seq(aliceSeq + 0), Fee((baseFee * 20) + 1), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 11), LastLedgerSeq(11), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 12), LastLedgerSeq(11), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 13), LastLedgerSeq(11), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 14), LastLedgerSeq(11), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 15), LastLedgerSeq(11), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 16), LastLedgerSeq(5), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 17), LastLedgerSeq(5), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 18), LastLedgerSeq(5), Ter(terQUEUED));
        env(noop(alice), Seq(aliceSeq + 19), LastLedgerSeq(11), Ter(terQUEUED));
        checkMetrics(*this, env, 10, std::nullopt, 2, 1);

        auto const bobSeq = env.seq(bob);
        // Ledger 4 gets 2 from bob and 1 from alice,
        // Ledger 5 gets 4 from bob,
        // Ledger 6 gets 5 from bob.
        for (int i = 0; i < 2 + 4 + 5; ++i)
        {
            env(noop(bob), Seq(bobSeq + i), Fee(baseFee * 20), Ter(terQUEUED));
        }
        checkMetrics(*this, env, 10 + 2 + 4 + 5, std::nullopt, 2, 1);
        // Close ledger 3
        env.close();
        checkMetrics(*this, env, 9 + 4 + 5, 20, 3, 2);
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 12);

        // Close ledger 4
        env.close();
        checkMetrics(*this, env, 9 + 5, 30, 4, 3);
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 12);

        // Close ledger 5
        env.close();
        // Three of Alice's txs expired.
        checkMetrics(*this, env, 6, 40, 5, 4);
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 12);

        // Top off Alice's queue again using Tickets so the sequence gap is
        // unaffected.
        env(noop(alice), ticket::Use(aliceSeq + 1), Ter(terQUEUED));
        env(noop(alice), ticket::Use(aliceSeq + 2), Ter(terQUEUED));
        env(noop(alice), ticket::Use(aliceSeq + 3), Ter(terQUEUED));
        env(noop(alice), ticket::Use(aliceSeq + 4), Ter(terQUEUED));
        env(noop(alice), ticket::Use(aliceSeq + 5), Ter(terQUEUED));
        env(noop(alice), ticket::Use(aliceSeq + 6), Ter(telCAN_NOT_QUEUE_FULL));
        checkMetrics(*this, env, 11, 40, 5, 4);

        // Even though alice's queue is full we can still slide in a couple
        // more transactions because she has a sequence gap.  But we
        // can only install a transaction that fills the bottom of the gap.
        // Explore that...

        // Verify that we can't queue a sequence-based transaction that
        // follows a gap.
        env(noop(alice), Seq(aliceSeq + 20), Ter(telCAN_NOT_QUEUE_FULL));

        // Verify that the transaction in front of the gap is still present
        // by attempting to replace it without a sufficient fee.
        env(noop(alice), Seq(aliceSeq + 15), Ter(telCAN_NOT_QUEUE_FEE));

        // We can't queue a transaction into the middle of the gap.  It must
        // go at the front.
        env(noop(alice), Seq(aliceSeq + 18), Ter(telCAN_NOT_QUEUE_FULL));
        env(noop(alice), Seq(aliceSeq + 17), Ter(telCAN_NOT_QUEUE_FULL));

        // Successfully put this transaction into the front of the gap.
        env(noop(alice), Seq(aliceSeq + 16), Ter(terQUEUED));

        // Still can't put a sequence-based transaction at the end of the gap.
        env(noop(alice), Seq(aliceSeq + 18), Ter(telCAN_NOT_QUEUE_FULL));

        // But we can still fill the gap from the front.
        env(noop(alice), Seq(aliceSeq + 17), Ter(terQUEUED));

        // Finally we can fill in the entire gap.
        env(noop(alice), Seq(aliceSeq + 18), Ter(terQUEUED));
        checkMetrics(*this, env, 14, 40, 5, 4);

        // Verify that nothing can be added now that the gap is filled.
        env(noop(alice), Seq(aliceSeq + 20), Ter(telCAN_NOT_QUEUE_FULL));

        // Close ledger 6.  That removes some of alice's transactions,
        // but alice adds some more transaction(s) so expectedCount
        // may not reduce to 8.
        env.close();
        checkMetrics(*this, env, 9, 50, 6, 5);
        BEAST_EXPECTS(
            env.seq(alice) == aliceSeq + 16,
            "alice: " + std::to_string(aliceSeq + 16) + ", " + std::to_string(env.seq(alice)));

        // Close ledger 7.  That should remove 3 more of alice's transactions.
        env.close();
        checkMetrics(*this, env, 2, 60, 7, 6);
        BEAST_EXPECTS(
            env.seq(alice) == aliceSeq + 19,
            "alice: " + std::to_string(aliceSeq + 19) + ", " + std::to_string(env.seq(alice)));

        // Close one last ledger to see all of alice's transactions moved
        // into the ledger, including the tickets
        env.close();
        checkMetrics(*this, env, 0, 70, 2, 7);
        BEAST_EXPECTS(
            env.seq(alice) == aliceSeq + 21,
            "alice: " + std::to_string(aliceSeq + 21) + ", " + std::to_string(env.seq(alice)));
    }

    void
    testSignAndSubmitSequence()
    {
        testcase("Autofilled sequence should account for TxQ");
        using namespace jtx;
        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "6"}}));
        auto const baseFee = env.current()->fees().base.drops();
        EnvSs envs(env);
        auto const& txQ = env.app().getTxQ();

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        env.fund(XRP(100000), alice, bob);

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, std::nullopt, 7, 6);

        // Queue up several transactions for alice sign-and-submit
        auto const aliceSeq = env.seq(alice);
        auto const lastLedgerSeq = env.current()->header().seq + 2;

        auto const submitParams = json::Value(json::ValueType::Object);
        for (int i = 0; i < 5; ++i)
        {
            if (i == 2)
            {
                envs(
                    noop(alice),
                    Fee(baseFee * 100),
                    Seq(kNone),
                    Json(jss::LastLedgerSequence, lastLedgerSeq),
                    Ter(terQUEUED))(submitParams);
            }
            else
            {
                envs(noop(alice), Fee(baseFee * 100), Seq(kNone), Ter(terQUEUED))(submitParams);
            }
        }
        checkMetrics(*this, env, 5, std::nullopt, 7, 6);
        {
            auto const aliceStat = txQ.getAccountTxs(alice.id());
            SeqProxy seq = SeqProxy::rawSequence(aliceSeq);
            BEAST_EXPECT(aliceStat.size() == 5);
            for (auto const& tx : aliceStat)
            {
                BEAST_EXPECT(tx.seqProxy == seq);
                BEAST_EXPECT(tx.feeLevel == FeeLevel64{kBaseFeeLevel.fee() * 100});
                if (seq.value() == aliceSeq + 2)
                {
                    BEAST_EXPECT(tx.lastValid && *tx.lastValid == lastLedgerSeq);
                }
                else
                {
                    BEAST_EXPECT(!tx.lastValid);
                }
                seq.advanceBy(1);
            }
        }
        // Put some txs in the queue for bob.
        // Give them a higher fee so they'll beat alice's.
        for (int i = 0; i < 8; ++i)
            envs(noop(bob), Fee(baseFee * 200), Seq(kNone), Ter(terQUEUED))();
        checkMetrics(*this, env, 13, std::nullopt, 7, 6);

        env.close();
        checkMetrics(*this, env, 5, 14, 8, 7);
        // Put some more txs in the queue for bob.
        // Give them a higher fee so they'll beat alice's.
        fillQueue(env, bob);
        for (int i = 0; i < 9; ++i)
            envs(noop(bob), Fee(baseFee * 200), Seq(kNone), Ter(terQUEUED))();
        checkMetrics(*this, env, 14, 14, 8, 7, 25601);
        env.close();
        // Put some more txs in the queue for bob.
        // Give them a higher fee so they'll beat alice's.
        fillQueue(env, bob);
        for (int i = 0; i < 10; ++i)
            envs(noop(bob), Fee(baseFee * 200), Seq(kNone), Ter(terQUEUED))();
        checkMetrics(*this, env, 15, 16, 9, 8);
        env.close();
        checkMetrics(*this, env, 4, 18, 10, 9);
        {
            // Bob has nothing left in the queue.
            auto const bobStat = txQ.getAccountTxs(bob.id());
            BEAST_EXPECT(bobStat.empty());
        }
        // Verify alice's tx got dropped as we BEAST_EXPECT, and that there's
        // a gap in her queued txs.
        {
            auto const aliceStat = txQ.getAccountTxs(alice.id());
            auto seq = aliceSeq;
            BEAST_EXPECT(aliceStat.size() == 4);
            for (auto const& tx : aliceStat)
            {
                // Skip over the missing one.
                if (seq == aliceSeq + 2)
                    ++seq;

                BEAST_EXPECT(tx.seqProxy.isSeq() && tx.seqProxy.value() == seq);
                BEAST_EXPECT(tx.feeLevel == FeeLevel64{kBaseFeeLevel.fee() * 100});
                BEAST_EXPECT(!tx.lastValid);
                ++seq;
            }
        }
        // Now, fill the gap.
        envs(noop(alice), Fee(baseFee * 100), Seq(kNone), Ter(terQUEUED))(submitParams);
        checkMetrics(*this, env, 5, 18, 10, 9);
        {
            auto const aliceStat = txQ.getAccountTxs(alice.id());
            auto seq = aliceSeq;
            BEAST_EXPECT(aliceStat.size() == 5);
            for (auto const& tx : aliceStat)
            {
                BEAST_EXPECT(tx.seqProxy.isSeq() && tx.seqProxy.value() == seq);
                BEAST_EXPECT(tx.feeLevel == FeeLevel64{kBaseFeeLevel * 100});
                BEAST_EXPECT(!tx.lastValid);
                ++seq;
            }
        }

        env.close();
        checkMetrics(*this, env, 0, 20, 5, 10);
        {
            // Bob's data has been cleaned up.
            auto const bobStat = txQ.getAccountTxs(bob.id());
            BEAST_EXPECT(bobStat.empty());
        }
        {
            auto const aliceStat = txQ.getAccountTxs(alice.id());
            BEAST_EXPECT(aliceStat.empty());
        }
    }

    void
    testAccountInfo()
    {
        using namespace jtx;
        testcase("account info");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));
        auto const baseFee = env.current()->fees().base.drops();
        EnvSs envs(env);

        Account const alice{"alice"};
        env.fund(XRP(1000000), alice);
        env.close();

        json::Value withQueue;
        withQueue[jss::account] = alice.human();
        withQueue[jss::queue] = true;

        json::Value withoutQueue;
        withoutQueue[jss::account] = alice.human();

        json::Value prevLedgerWithQueue;
        prevLedgerWithQueue[jss::account] = alice.human();
        prevLedgerWithQueue[jss::queue] = true;
        prevLedgerWithQueue[jss::ledger_index] = 3;
        BEAST_EXPECT(env.current()->header().seq > 3);

        {
            // account_info without the "queue" argument.
            auto const info = env.rpc("json", "account_info", to_string(withoutQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            BEAST_EXPECT(!info[jss::result].isMember(jss::queue_data));
        }
        {
            // account_info with the "queue" argument.
            auto const info = env.rpc("json", "account_info", to_string(withQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            auto const& result = info[jss::result];
            BEAST_EXPECT(result.isMember(jss::queue_data));
            auto const& queueData = result[jss::queue_data];
            BEAST_EXPECT(queueData.isObject());
            BEAST_EXPECT(queueData.isMember(jss::txn_count));
            BEAST_EXPECT(queueData[jss::txn_count] == 0);
            BEAST_EXPECT(!queueData.isMember(jss::lowest_sequence));
            BEAST_EXPECT(!queueData.isMember(jss::highest_sequence));
            BEAST_EXPECT(!queueData.isMember(jss::auth_change_queued));
            BEAST_EXPECT(!queueData.isMember(jss::max_spend_drops_total));
            BEAST_EXPECT(!queueData.isMember(jss::transactions));
        }
        checkMetrics(*this, env, 0, 6, 0, 3);

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 6, 4, 3);

        {
            auto const info = env.rpc("json", "account_info", to_string(withQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            auto const& result = info[jss::result];
            BEAST_EXPECT(result.isMember(jss::queue_data));
            auto const& queueData = result[jss::queue_data];
            BEAST_EXPECT(queueData.isObject());
            BEAST_EXPECT(queueData.isMember(jss::txn_count));
            BEAST_EXPECT(queueData[jss::txn_count] == 0);
            BEAST_EXPECT(!queueData.isMember(jss::lowest_sequence));
            BEAST_EXPECT(!queueData.isMember(jss::highest_sequence));
            BEAST_EXPECT(!queueData.isMember(jss::auth_change_queued));
            BEAST_EXPECT(!queueData.isMember(jss::max_spend_drops_total));
            BEAST_EXPECT(!queueData.isMember(jss::transactions));
        }

        auto const submitParams = json::Value(json::ValueType::Object);
        envs(noop(alice), Fee(baseFee * 10), Seq(kNone), Ter(terQUEUED))(submitParams);
        envs(noop(alice), Fee(baseFee * 10), Seq(kNone), Ter(terQUEUED))(submitParams);
        envs(noop(alice), Fee(baseFee * 10), Seq(kNone), Ter(terQUEUED))(submitParams);
        envs(noop(alice), Fee(baseFee * 10), Seq(kNone), Ter(terQUEUED))(submitParams);
        checkMetrics(*this, env, 4, 6, 4, 3);

        {
            auto const info = env.rpc("json", "account_info", to_string(withQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            auto const& result = info[jss::result];
            auto const& data = result[jss::account_data];
            BEAST_EXPECT(result.isMember(jss::queue_data));
            auto const& queueData = result[jss::queue_data];
            BEAST_EXPECT(queueData.isObject());
            BEAST_EXPECT(queueData.isMember(jss::txn_count));
            BEAST_EXPECT(queueData[jss::txn_count] == 4);
            BEAST_EXPECT(queueData.isMember(jss::lowest_sequence));
            BEAST_EXPECT(queueData[jss::lowest_sequence] == data[jss::Sequence]);
            BEAST_EXPECT(queueData.isMember(jss::highest_sequence));
            BEAST_EXPECT(
                queueData[jss::highest_sequence] ==
                data[jss::Sequence].asUInt() + queueData[jss::txn_count].asUInt() - 1);
            BEAST_EXPECT(queueData.isMember(jss::auth_change_queued));
            BEAST_EXPECT(queueData[jss::auth_change_queued] == false);
            BEAST_EXPECT(queueData.isMember(jss::max_spend_drops_total));
            BEAST_EXPECT(queueData[jss::max_spend_drops_total] == std::to_string(baseFee * 40));
            BEAST_EXPECT(queueData.isMember(jss::transactions));
            auto const& queued = queueData[jss::transactions];
            BEAST_EXPECT(queued.size() == queueData[jss::txn_count]);
            for (unsigned i = 0; i < queued.size(); ++i)
            {
                auto const& item = queued[i];
                BEAST_EXPECT(item[jss::seq] == data[jss::Sequence].asInt() + i);
                BEAST_EXPECT(item[jss::fee_level] == std::to_string(kBaseFeeLevel.fee() * 10));
                BEAST_EXPECT(!item.isMember(jss::LastLedgerSequence));

                BEAST_EXPECT(item.isMember(jss::fee));
                BEAST_EXPECT(item[jss::fee] == std::to_string(baseFee * 10));
                BEAST_EXPECT(item.isMember(jss::max_spend_drops));
                BEAST_EXPECT(item[jss::max_spend_drops] == std::to_string(baseFee * 10));
                BEAST_EXPECT(item.isMember(jss::auth_change));
                BEAST_EXPECT(item[jss::auth_change].asBool() == false);
            }
        }

        // Drain the queue so we can queue up a blocker.
        env.close();
        checkMetrics(*this, env, 0, 8, 4, 4);

        // Fill the ledger and then queue up a blocker.
        envs(noop(alice), Seq(kNone))(submitParams);

        envs(
            fset(alice, asfAccountTxnID),
            Fee(baseFee * 10),
            Seq(kNone),
            Json(jss::LastLedgerSequence, 10),
            Ter(terQUEUED))(submitParams);
        checkMetrics(*this, env, 1, 8, 5, 4);

        {
            auto const info = env.rpc("json", "account_info", to_string(withQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            auto const& result = info[jss::result];
            auto const& data = result[jss::account_data];
            BEAST_EXPECT(result.isMember(jss::queue_data));
            auto const& queueData = result[jss::queue_data];
            BEAST_EXPECT(queueData.isObject());
            BEAST_EXPECT(queueData.isMember(jss::txn_count));
            BEAST_EXPECT(queueData[jss::txn_count] == 1);
            BEAST_EXPECT(queueData.isMember(jss::lowest_sequence));
            BEAST_EXPECT(queueData[jss::lowest_sequence] == data[jss::Sequence]);
            BEAST_EXPECT(queueData.isMember(jss::highest_sequence));
            BEAST_EXPECT(
                queueData[jss::highest_sequence] ==
                data[jss::Sequence].asUInt() + queueData[jss::txn_count].asUInt() - 1);
            BEAST_EXPECT(queueData.isMember(jss::auth_change_queued));
            BEAST_EXPECT(queueData[jss::auth_change_queued] == true);
            BEAST_EXPECT(queueData.isMember(jss::max_spend_drops_total));
            BEAST_EXPECT(queueData[jss::max_spend_drops_total] == std::to_string(baseFee * 10));
            BEAST_EXPECT(queueData.isMember(jss::transactions));
            auto const& queued = queueData[jss::transactions];
            BEAST_EXPECT(queued.size() == queueData[jss::txn_count]);
            for (unsigned i = 0; i < queued.size(); ++i)
            {
                auto const& item = queued[i];
                BEAST_EXPECT(item[jss::seq] == data[jss::Sequence].asInt() + i);
                BEAST_EXPECT(item[jss::fee_level] == std::to_string(kBaseFeeLevel.fee() * 10));
                BEAST_EXPECT(item.isMember(jss::fee));
                BEAST_EXPECT(item[jss::fee] == std::to_string(baseFee * 10));
                BEAST_EXPECT(item.isMember(jss::max_spend_drops));
                BEAST_EXPECT(item[jss::max_spend_drops] == std::to_string(baseFee * 10));
                BEAST_EXPECT(item.isMember(jss::auth_change));

                if (i == queued.size() - 1)
                {
                    BEAST_EXPECT(item[jss::auth_change].asBool() == true);
                    BEAST_EXPECT(item.isMember(jss::LastLedgerSequence));
                    BEAST_EXPECT(item[jss::LastLedgerSequence] == 10);
                }
                else
                {
                    BEAST_EXPECT(item[jss::auth_change].asBool() == false);
                    BEAST_EXPECT(!item.isMember(jss::LastLedgerSequence));
                }
            }
        }

        envs(noop(alice), Fee(baseFee * 10), Seq(kNone), Ter(telCAN_NOT_QUEUE_BLOCKED))(
            submitParams);
        checkMetrics(*this, env, 1, 8, 5, 4);

        {
            auto const info = env.rpc("json", "account_info", to_string(withQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            auto const& result = info[jss::result];
            auto const& data = result[jss::account_data];
            BEAST_EXPECT(result.isMember(jss::queue_data));
            auto const& queueData = result[jss::queue_data];
            BEAST_EXPECT(queueData.isObject());
            BEAST_EXPECT(queueData.isMember(jss::txn_count));
            BEAST_EXPECT(queueData[jss::txn_count] == 1);
            BEAST_EXPECT(queueData.isMember(jss::lowest_sequence));
            BEAST_EXPECT(queueData[jss::lowest_sequence] == data[jss::Sequence]);
            BEAST_EXPECT(queueData.isMember(jss::highest_sequence));
            BEAST_EXPECT(
                queueData[jss::highest_sequence] ==
                data[jss::Sequence].asUInt() + queueData[jss::txn_count].asUInt() - 1);
            BEAST_EXPECT(queueData.isMember(jss::auth_change_queued));
            BEAST_EXPECT(queueData[jss::auth_change_queued].asBool());
            BEAST_EXPECT(queueData.isMember(jss::max_spend_drops_total));
            BEAST_EXPECT(queueData[jss::max_spend_drops_total] == std::to_string(baseFee * 10));
            BEAST_EXPECT(queueData.isMember(jss::transactions));
            auto const& queued = queueData[jss::transactions];
            BEAST_EXPECT(queued.size() == queueData[jss::txn_count]);
            for (unsigned i = 0; i < queued.size(); ++i)
            {
                auto const& item = queued[i];
                BEAST_EXPECT(item[jss::seq] == data[jss::Sequence].asInt() + i);
                BEAST_EXPECT(item[jss::fee_level] == std::to_string(kBaseFeeLevel.fee() * 10));

                if (i == queued.size() - 1)
                {
                    BEAST_EXPECT(item.isMember(jss::fee));
                    BEAST_EXPECT(item[jss::fee] == std::to_string(baseFee * 10));
                    BEAST_EXPECT(item.isMember(jss::max_spend_drops));
                    BEAST_EXPECT(item[jss::max_spend_drops] == std::to_string(baseFee * 10));
                    BEAST_EXPECT(item.isMember(jss::auth_change));
                    BEAST_EXPECT(item[jss::auth_change].asBool());
                    BEAST_EXPECT(item.isMember(jss::LastLedgerSequence));
                    BEAST_EXPECT(item[jss::LastLedgerSequence] == 10);
                }
                else
                {
                    BEAST_EXPECT(item.isMember(jss::fee));
                    BEAST_EXPECT(item[jss::fee] == std::to_string(baseFee * 10));
                    BEAST_EXPECT(item.isMember(jss::max_spend_drops));
                    BEAST_EXPECT(item[jss::max_spend_drops] == std::to_string(baseFee * 10));
                    BEAST_EXPECT(item.isMember(jss::auth_change));
                    BEAST_EXPECT(!item[jss::auth_change].asBool());
                    BEAST_EXPECT(!item.isMember(jss::LastLedgerSequence));
                }
            }
        }

        {
            auto const info = env.rpc("json", "account_info", to_string(prevLedgerWithQueue));
            BEAST_EXPECT(info[jss::result][jss::error] == "invalidParams");
            BEAST_EXPECT(info[jss::result][jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(info[jss::result][jss::error_message] == "Invalid parameters.");
        }

        env.close();
        checkMetrics(*this, env, 0, 10, 2, 5);
        env.close();
        checkMetrics(*this, env, 0, 10, 0, 5);

        {
            auto const info = env.rpc("json", "account_info", to_string(withQueue));
            BEAST_EXPECT(
                info.isMember(jss::result) && info[jss::result].isMember(jss::account_data));
            auto const& result = info[jss::result];
            BEAST_EXPECT(result.isMember(jss::queue_data));
            auto const& queueData = result[jss::queue_data];
            BEAST_EXPECT(queueData.isObject());
            BEAST_EXPECT(queueData.isMember(jss::txn_count));
            BEAST_EXPECT(queueData[jss::txn_count] == 0);
            BEAST_EXPECT(!queueData.isMember(jss::lowest_sequence));
            BEAST_EXPECT(!queueData.isMember(jss::highest_sequence));
            BEAST_EXPECT(!queueData.isMember(jss::auth_change_queued));
            BEAST_EXPECT(!queueData.isMember(jss::max_spend_drops_total));
            BEAST_EXPECT(!queueData.isMember(jss::transactions));
        }
    }

    void
    testServerInfo()
    {
        using namespace jtx;
        testcase("server info");

        auto cfg = makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}});
        cfg->localLoadFeeUpdatesEnabled = false;
        Env env(*this, std::move(cfg));
        auto const baseFee = env.current()->fees().base.drops();
        EnvSs envs(env);

        Account const alice{"alice"};
        env.fund(XRP(1000000), alice);
        env.close();

        {
            auto const serverInfo = env.rpc("server_info");
            BEAST_EXPECT(
                serverInfo.isMember(jss::result) && serverInfo[jss::result].isMember(jss::info));
            auto const& info = serverInfo[jss::result][jss::info];
            BEAST_EXPECT(info.isMember(jss::load_factor) && info[jss::load_factor] == 1);
            BEAST_EXPECT(!info.isMember(jss::load_factor_server));
            BEAST_EXPECT(!info.isMember(jss::load_factor_local));
            BEAST_EXPECT(!info.isMember(jss::load_factor_net));
            BEAST_EXPECT(!info.isMember(jss::load_factor_fee_escalation));
        }
        {
            auto const serverState = env.rpc("server_state");
            auto const& state = serverState[jss::result][jss::state];
            BEAST_EXPECT(state.isMember(jss::load_factor) && state[jss::load_factor] == 256);
            BEAST_EXPECT(state.isMember(jss::load_base) && state[jss::load_base] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_server) && state[jss::load_factor_server] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_escalation) &&
                state[jss::load_factor_fee_escalation] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_queue) &&
                state[jss::load_factor_fee_queue] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_reference) &&
                state[jss::load_factor_fee_reference] == 256);
        }

        checkMetrics(*this, env, 0, 6, 0, 3);

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 6, 4, 3);

        auto aliceSeq = env.seq(alice);
        auto const submitParams = json::Value(json::ValueType::Object);
        for (auto i = 0; i < 4; ++i)
            envs(noop(alice), Fee(baseFee * 10), Seq(aliceSeq + i), Ter(terQUEUED))(submitParams);
        checkMetrics(*this, env, 4, 6, 4, 3);

        {
            auto const serverInfo = env.rpc("server_info");
            BEAST_EXPECT(
                serverInfo.isMember(jss::result) && serverInfo[jss::result].isMember(jss::info));
            auto const& info = serverInfo[jss::result][jss::info];
            // Avoid double rounding issues by comparing to a range.
            BEAST_EXPECT(
                info.isMember(jss::load_factor) && info[jss::load_factor] > 888.88 &&
                info[jss::load_factor] < 888.89);
            BEAST_EXPECT(
                info.isMember(jss::load_factor_server) && info[jss::load_factor_server] == 1);
            BEAST_EXPECT(!info.isMember(jss::load_factor_local));
            BEAST_EXPECT(!info.isMember(jss::load_factor_net));
            BEAST_EXPECT(
                info.isMember(jss::load_factor_fee_escalation) &&
                info[jss::load_factor_fee_escalation] > 888.88 &&
                info[jss::load_factor_fee_escalation] < 888.89);
        }
        {
            auto const serverState = env.rpc("server_state");
            auto const& state = serverState[jss::result][jss::state];
            BEAST_EXPECT(state.isMember(jss::load_factor) && state[jss::load_factor] == 227555);
            BEAST_EXPECT(state.isMember(jss::load_base) && state[jss::load_base] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_server) && state[jss::load_factor_server] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_escalation) &&
                state[jss::load_factor_fee_escalation] == 227555);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_queue) &&
                state[jss::load_factor_fee_queue] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_reference) &&
                state[jss::load_factor_fee_reference] == 256);
        }

        env.app().getFeeTrack().setRemoteFee(256000);

        {
            auto const serverInfo = env.rpc("server_info");
            BEAST_EXPECT(
                serverInfo.isMember(jss::result) && serverInfo[jss::result].isMember(jss::info));
            auto const& info = serverInfo[jss::result][jss::info];
            // Avoid double rounding issues by comparing to a range.
            BEAST_EXPECT(info.isMember(jss::load_factor) && info[jss::load_factor] == 1000);
            BEAST_EXPECT(!info.isMember(jss::load_factor_server));
            BEAST_EXPECT(!info.isMember(jss::load_factor_local));
            BEAST_EXPECT(info.isMember(jss::load_factor_net) && info[jss::load_factor_net] == 1000);
            BEAST_EXPECT(
                info.isMember(jss::load_factor_fee_escalation) &&
                info[jss::load_factor_fee_escalation] > 888.88 &&
                info[jss::load_factor_fee_escalation] < 888.89);
        }
        {
            auto const serverState = env.rpc("server_state");
            auto const& state = serverState[jss::result][jss::state];
            BEAST_EXPECT(state.isMember(jss::load_factor) && state[jss::load_factor] == 256000);
            BEAST_EXPECT(state.isMember(jss::load_base) && state[jss::load_base] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_server) &&
                state[jss::load_factor_server] == 256000);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_escalation) &&
                state[jss::load_factor_fee_escalation] == 227555);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_queue) &&
                state[jss::load_factor_fee_queue] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_reference) &&
                state[jss::load_factor_fee_reference] == 256);
        }

        env.app().getFeeTrack().setRemoteFee(256);

        static constexpr std::uint32_t kRaisedLoadFactor = 625;
        static constexpr double kRaisedLoadRatioMin = 2.4414;
        static constexpr double kRaisedLoadRatioMax = 2.4415;

        for (int i = 0; i < 5; ++i)
            env.app().getFeeTrack().raiseLocalFee();

        BEAST_EXPECT(env.app().getFeeTrack().getLoadFactor() == kRaisedLoadFactor);

        {
            auto const serverInfo = env.rpc("server_info");
            BEAST_EXPECT(
                serverInfo.isMember(jss::result) && serverInfo[jss::result].isMember(jss::info));
            auto const& info = serverInfo[jss::result][jss::info];
            // Avoid double rounding issues by comparing to a range.
            BEAST_EXPECT(
                info.isMember(jss::load_factor) && info[jss::load_factor] > 888.88 &&
                info[jss::load_factor] < 888.89);
            BEAST_EXPECT(
                info.isMember(jss::load_factor_server) &&
                info[jss::load_factor_server] > kRaisedLoadRatioMin &&
                info[jss::load_factor_server] < kRaisedLoadRatioMax);
            BEAST_EXPECT(
                info.isMember(jss::load_factor_local) &&
                info[jss::load_factor_local] > kRaisedLoadRatioMin &&
                info[jss::load_factor_local] < kRaisedLoadRatioMax);
            BEAST_EXPECT(!info.isMember(jss::load_factor_net));
            BEAST_EXPECT(
                info.isMember(jss::load_factor_fee_escalation) &&
                info[jss::load_factor_fee_escalation] > 888.88 &&
                info[jss::load_factor_fee_escalation] < 888.89);
        }
        {
            auto const serverState = env.rpc("server_state");
            auto const& state = serverState[jss::result][jss::state];
            BEAST_EXPECT(state.isMember(jss::load_factor) && state[jss::load_factor] == 227555);
            BEAST_EXPECT(state.isMember(jss::load_base) && state[jss::load_base] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_server) &&
                state[jss::load_factor_server] == kRaisedLoadFactor);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_escalation) &&
                state[jss::load_factor_fee_escalation] == 227555);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_queue) &&
                state[jss::load_factor_fee_queue] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_reference) &&
                state[jss::load_factor_fee_reference] == 256);
        }

        env.close();

        {
            auto const serverInfo = env.rpc("server_info");
            BEAST_EXPECT(
                serverInfo.isMember(jss::result) && serverInfo[jss::result].isMember(jss::info));
            auto const& info = serverInfo[jss::result][jss::info];
            // Avoid double rounding issues by comparing to a range.
            BEAST_EXPECT(
                info.isMember(jss::load_factor) && info[jss::load_factor] > kRaisedLoadRatioMin &&
                info[jss::load_factor] < kRaisedLoadRatioMax);
            BEAST_EXPECT(!info.isMember(jss::load_factor_server));
            BEAST_EXPECT(
                info.isMember(jss::load_factor_local) &&
                info[jss::load_factor_local] > kRaisedLoadRatioMin &&
                info[jss::load_factor_local] < kRaisedLoadRatioMax);
            BEAST_EXPECT(!info.isMember(jss::load_factor_net));
            BEAST_EXPECT(!info.isMember(jss::load_factor_fee_escalation));
        }
        {
            auto const serverState = env.rpc("server_state");
            auto const& state = serverState[jss::result][jss::state];
            BEAST_EXPECT(
                state.isMember(jss::load_factor) && state[jss::load_factor] == kRaisedLoadFactor);
            BEAST_EXPECT(state.isMember(jss::load_base) && state[jss::load_base] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_server) &&
                state[jss::load_factor_server] == kRaisedLoadFactor);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_escalation) &&
                state[jss::load_factor_fee_escalation] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_queue) &&
                state[jss::load_factor_fee_queue] == 256);
            BEAST_EXPECT(
                state.isMember(jss::load_factor_fee_reference) &&
                state[jss::load_factor_fee_reference] == 256);
        }
    }

    void
    testServerSubscribe()
    {
        using namespace jtx;
        testcase("server subscribe");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));
        auto const baseFee = env.current()->fees().base.drops();

        json::Value stream;
        stream[jss::streams] = json::ValueType::Array;
        stream[jss::streams].append("server");
        auto wsc = makeWSClient(env.app().config());
        {
            auto jv = wsc->invoke("subscribe", stream);
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        // NOLINTNEXTLINE(misc-const-correctness)
        Account a{"a"}, b{"b"}, c{"c"}, d{"d"}, e{"e"}, f{"f"}, g{"g"}, h{"h"}, i{"i"};

        // Fund the first few accounts at non escalated fee
        env.fund(XRP(50000), noripple(a, b, c, d));
        checkMetrics(*this, env, 0, std::nullopt, 4, 3);

        // First transaction establishes the messaging
        using namespace std::chrono_literals;
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::type] == "serverStatus" && jv.isMember(jss::load_factor) &&
                jv[jss::load_factor] == 256 && jv.isMember(jss::load_base) &&
                jv[jss::load_base] == 256 && jv.isMember(jss::load_factor_server) &&
                jv[jss::load_factor_server] == 256 &&
                jv.isMember(jss::load_factor_fee_escalation) &&
                jv[jss::load_factor_fee_escalation] == 256 &&
                jv.isMember(jss::load_factor_fee_queue) && jv[jss::load_factor_fee_queue] == 256 &&
                jv.isMember(jss::load_factor_fee_reference) &&
                jv[jss::load_factor_fee_reference] == 256;
        }));
        // Last transaction escalates the fee
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::type] == "serverStatus" && jv.isMember(jss::load_factor) &&
                jv[jss::load_factor] == 227555 && jv.isMember(jss::load_base) &&
                jv[jss::load_base] == 256 && jv.isMember(jss::load_factor_server) &&
                jv[jss::load_factor_server] == 256 &&
                jv.isMember(jss::load_factor_fee_escalation) &&
                jv[jss::load_factor_fee_escalation] == 227555 &&
                jv.isMember(jss::load_factor_fee_queue) && jv[jss::load_factor_fee_queue] == 256 &&
                jv.isMember(jss::load_factor_fee_reference) &&
                jv[jss::load_factor_fee_reference] == 256;
        }));

        env.close();

        // Closing ledger should publish a status update
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::type] == "serverStatus" && jv.isMember(jss::load_factor) &&
                jv[jss::load_factor] == 256 && jv.isMember(jss::load_base) &&
                jv[jss::load_base] == 256 && jv.isMember(jss::load_factor_server) &&
                jv[jss::load_factor_server] == 256 &&
                jv.isMember(jss::load_factor_fee_escalation) &&
                jv[jss::load_factor_fee_escalation] == 256 &&
                jv.isMember(jss::load_factor_fee_queue) && jv[jss::load_factor_fee_queue] == 256 &&
                jv.isMember(jss::load_factor_fee_reference) &&
                jv[jss::load_factor_fee_reference] == 256;
        }));

        checkMetrics(*this, env, 0, 8, 0, 4);

        // Fund then next few accounts at non escalated fee
        env.fund(XRP(50000), noripple(e, f, g, h, i));

        // Extra transactions with low fee are queued
        auto const queued = Ter(terQUEUED);
        env(noop(a), Fee(baseFee), queued);
        env(noop(b), Fee(baseFee), queued);
        env(noop(c), Fee(baseFee), queued);
        env(noop(d), Fee(baseFee), queued);
        env(noop(e), Fee(baseFee), queued);
        env(noop(f), Fee(baseFee), queued);
        env(noop(g), Fee(baseFee), queued);
        checkMetrics(*this, env, 7, 8, 5, 4);

        // Last transaction escalates the fee
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::type] == "serverStatus" && jv.isMember(jss::load_factor) &&
                jv[jss::load_factor] == 200000 && jv.isMember(jss::load_base) &&
                jv[jss::load_base] == 256 && jv.isMember(jss::load_factor_server) &&
                jv[jss::load_factor_server] == 256 &&
                jv.isMember(jss::load_factor_fee_escalation) &&
                jv[jss::load_factor_fee_escalation] == 200000 &&
                jv.isMember(jss::load_factor_fee_queue) && jv[jss::load_factor_fee_queue] == 256 &&
                jv.isMember(jss::load_factor_fee_reference) &&
                jv[jss::load_factor_fee_reference] == 256;
        }));

        env.close();
        //  Ledger close publishes with escalated fees for queued transactions
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::type] == "serverStatus" && jv.isMember(jss::load_factor) &&
                jv[jss::load_factor] == 184320 && jv.isMember(jss::load_base) &&
                jv[jss::load_base] == 256 && jv.isMember(jss::load_factor_server) &&
                jv[jss::load_factor_server] == 256 &&
                jv.isMember(jss::load_factor_fee_escalation) &&
                jv[jss::load_factor_fee_escalation] == 184320 &&
                jv.isMember(jss::load_factor_fee_queue) && jv[jss::load_factor_fee_queue] == 256 &&
                jv.isMember(jss::load_factor_fee_reference) &&
                jv[jss::load_factor_fee_reference] == 256;
        }));

        env.close();
        // ledger close clears queue so fee is back to normal
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::type] == "serverStatus" && jv.isMember(jss::load_factor) &&
                jv[jss::load_factor] == 256 && jv.isMember(jss::load_base) &&
                jv[jss::load_base] == 256 && jv.isMember(jss::load_factor_server) &&
                jv[jss::load_factor_server] == 256 &&
                jv.isMember(jss::load_factor_fee_escalation) &&
                jv[jss::load_factor_fee_escalation] == 256 &&
                jv.isMember(jss::load_factor_fee_queue) && jv[jss::load_factor_fee_queue] == 256 &&
                jv.isMember(jss::load_factor_fee_reference) &&
                jv[jss::load_factor_fee_reference] == 256;
        }));
        // Drain any extra serverStatus messages that may arrive
        // asynchronously from the ledger close processing.  The drain
        // is bounded so the test cannot hang if serverStatus keeps
        // arriving (e.g. LoadManager raising/lowering fees).
        auto const drainDeadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < drainDeadline)
        {
            if (!wsc->findMsg(1s, [&](auto const& jv) { return jv[jss::type] == "serverStatus"; }))
            {
                break;
            }
        }

        auto jv = wsc->invoke("unsubscribe", stream);
        BEAST_EXPECT(jv[jss::status] == "success");
    }

    void
    testClearQueuedAccountTxs()
    {
        using namespace jtx;
        testcase("clear queued acct txs");

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));
        auto const baseFee = env.current()->fees().base.drops();
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);
        env.fund(XRP(50000000), alice, bob);

        fillQueue(env, alice);

        auto const calcTotalFee = [&](std::int64_t alreadyPaid,
                                      std::optional<std::size_t> numToClear =
                                          std::nullopt) -> std::uint64_t {
            auto totalFactor = 0;
            auto const metrics = env.app().getTxQ().getMetrics(*env.current());
            if (!numToClear)
                numToClear.emplace(metrics.txCount + 1);
            for (int i = 0; i < *numToClear; ++i)
            {
                auto const inLedger = metrics.txInLedger + i;
                totalFactor += inLedger * inLedger;
            }

            auto const den = (metrics.txPerLedger * metrics.txPerLedger);
            FeeLevel64 const feeLevel =
                (metrics.medFeeLevel * totalFactor + FeeLevel64{den - 1}) / den;

            auto result = toDrops(feeLevel, env.current()->fees().base).drops();

            // Subtract the fees already paid
            result -= alreadyPaid;
            // round up
            ++result;
            return result;
        };

        testcase("straightforward positive case");
        {
            // Queue up some transactions at a too-low fee.
            auto aliceSeq = env.seq(alice);
            std::uint64_t totalPaid = 0;
            for (int i = 0; i < 2; ++i)
            {
                env(noop(alice), Fee(baseFee * 10), Seq(aliceSeq++), Ter(terQUEUED));
                totalPaid += baseFee * 10;
            }

            // Queue up a transaction paying the open ledger fee
            // This will be the first tx to call the operative function,
            // but it won't succeed.
            totalPaid += openLedgerCost(env).drops();
            env(noop(alice), Fee(openLedgerCost(env)), Seq(aliceSeq++), Ter(terQUEUED));

            checkMetrics(*this, env, 3, std::nullopt, 4, 3);

            // Figure out how much it would cost to cover all the
            // queued txs + itself
            std::uint64_t totalFee = calcTotalFee(totalPaid);
            --totalFee;

            // Submit a transaction with that fee. It will get queued
            // because the fee level calculation rounds down. This is
            // the edge case test.
            env(noop(alice), Fee(totalFee), Seq(aliceSeq++), Ter(terQUEUED));

            checkMetrics(*this, env, 4, std::nullopt, 4, 3);

            // Now repeat the process including the new tx
            // and avoiding the rounding error
            totalPaid += totalFee;
            totalFee = calcTotalFee(totalPaid);

            // Submit a transaction with that fee. It will succeed.
            env(noop(alice), Fee(totalFee), Seq(aliceSeq++));

            checkMetrics(*this, env, 0, std::nullopt, 9, 3);
        }

        testcase("replace last tx with enough to clear queue");
        {
            // Queue up some transactions at a too-low fee.
            auto aliceSeq = env.seq(alice);
            uint64_t totalPaid = 0;
            for (int i = 0; i < 2; ++i)
            {
                env(noop(alice), Fee(baseFee * 10), Seq(aliceSeq++), Ter(terQUEUED));
                totalPaid += baseFee * 10;
            }

            // Queue up a transaction paying the open ledger fee
            // This will be the first tx to call the operative function,
            // but it won't succeed.
            env(noop(alice), Fee(openLedgerCost(env)), Seq(aliceSeq++), Ter(terQUEUED));

            checkMetrics(*this, env, 3, std::nullopt, 9, 3);

            // Figure out how much it would cost to cover all the
            // queued txs + itself
            auto const metrics = env.app().getTxQ().getMetrics(*env.current());
            std::uint64_t const totalFee = calcTotalFee(totalPaid, metrics.txCount);
            // Replacing the last tx with the large fee succeeds.
            --aliceSeq;
            env(noop(alice), Fee(totalFee), Seq(aliceSeq++));

            // The queue is clear
            checkMetrics(*this, env, 0, std::nullopt, 12, 3);

            env.close();
            checkMetrics(*this, env, 0, 24, 0, 12);
        }

        testcase("replace middle tx with enough to clear queue");
        {
            fillQueue(env, alice);
            // Queue up some transactions at a too-low fee.
            auto aliceSeq = env.seq(alice);
            for (int i = 0; i < 5; ++i)
            {
                env(noop(alice), Fee(baseFee * 10), Seq(aliceSeq++), Ter(terQUEUED));
            }

            checkMetrics(*this, env, 5, 24, 13, 12);

            // Figure out how much it would cost to cover 3 txns
            uint64_t const totalFee = calcTotalFee(baseFee * 10 * 2, 3);
            // Replacing the last tx with the large fee succeeds.
            aliceSeq -= 3;
            env(noop(alice), Fee(totalFee), Seq(aliceSeq++));

            checkMetrics(*this, env, 2, 24, 16, 12);
            auto const aliceQueue = env.app().getTxQ().getAccountTxs(alice.id());
            BEAST_EXPECT(aliceQueue.size() == 2);
            SeqProxy seq = SeqProxy::rawSequence(aliceSeq);
            for (auto const& tx : aliceQueue)
            {
                BEAST_EXPECT(tx.seqProxy == seq);
                BEAST_EXPECT(tx.feeLevel == FeeLevel64{kBaseFeeLevel.fee() * 10});
                seq.advanceBy(1);
            }

            // Close the ledger to clear the queue
            env.close();
            checkMetrics(*this, env, 0, 32, 2, 16);
        }

        testcase("clear queue failure (load)");
        {
            fillQueue(env, alice);
            // Queue up some transactions at a too-low fee.
            auto aliceSeq = env.seq(alice);
            uint64_t totalPaid = 0;
            for (int i = 0; i < 2; ++i)
            {
                env(noop(alice), Fee(baseFee * 20), Seq(aliceSeq++), Ter(terQUEUED));
                totalPaid += baseFee * 20;
            }
            for (int i = 0; i < 2; ++i)
            {
                env(noop(alice), Fee(baseFee * 2.2), Seq(aliceSeq++), Ter(terQUEUED));
                totalPaid += baseFee * 2.2;
            }

            checkMetrics(*this, env, 4, 32, 17, 16);

            // Figure out how much it would cost to cover all the txns
            //  + 1
            std::uint64_t const totalFee = calcTotalFee(totalPaid);
            // This fee should be enough, but oh no! Server load went up!
            auto& feeTrack = env.app().getFeeTrack();
            auto const origFee = feeTrack.getRemoteFee();
            feeTrack.setRemoteFee(origFee * 5);
            // Instead the tx gets queued, and all of the queued
            // txs stay in the queue.
            env(noop(alice), Fee(totalFee), Seq(aliceSeq++), Ter(terQUEUED));

            // The original last transaction is still in the queue
            checkMetrics(*this, env, 5, 32, 17, 16);

            // With high load, some of the txs stay in the queue
            env.close();
            checkMetrics(*this, env, 3, 34, 2, 17);

            // Load drops back down
            feeTrack.setRemoteFee(origFee);

            // Because of the earlier failure, alice can not clear the queue,
            // no matter how high the fee
            fillQueue(env, bob);
            checkMetrics(*this, env, 3, 34, 18, 17);

            env(noop(alice), Fee(XRP(1)), Seq(aliceSeq++), Ter(terQUEUED));
            checkMetrics(*this, env, 4, 34, 18, 17);

            // With normal load, those txs get into the ledger
            env.close();
            checkMetrics(*this, env, 0, 36, 4, 18);
        }
    }

    void
    testScaling()
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        testcase("scaling");

        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "3"},
                    {Keys::kNormalConsensusIncreasePercent, "25"},
                    {Keys::kSlowConsensusDecreasePercent, "50"},
                    {Keys::kTargetTxnInLedger, "10"},
                    {Keys::kMaximumTxnPerAccount, "200"},
                }));
            auto const alice = Account("alice");

            checkMetrics(*this, env, 0, std::nullopt, 0, 3);
            env.fund(XRP(50000000), alice);

            fillQueue(env, alice);
            checkMetrics(*this, env, 0, std::nullopt, 4, 3);
            auto seqAlice = env.seq(alice);
            auto txCount = 140;
            for (int i = 0; i < txCount; ++i)
                env(noop(alice), Seq(seqAlice++), Ter(terQUEUED));
            checkMetrics(*this, env, txCount, std::nullopt, 4, 3);

            // Close a few ledgers successfully, so the limit grows

            env.close();
            // 4 + 25% = 5
            txCount -= 6;
            checkMetrics(*this, env, txCount, 10, 6, 5, 257);

            env.close();
            // 6 + 25% = 7
            txCount -= 8;
            checkMetrics(*this, env, txCount, 14, 8, 7, 257);

            env.close();
            // 8 + 25% = 10
            txCount -= 11;
            checkMetrics(*this, env, txCount, 20, 11, 10, 257);

            env.close();
            // 11 + 25% = 13
            txCount -= 14;
            checkMetrics(*this, env, txCount, 26, 14, 13, 257);

            env.close();
            // 14 + 25% = 17
            txCount -= 18;
            checkMetrics(*this, env, txCount, 34, 18, 17, 257);

            env.close();
            // 18 + 25% = 22
            txCount -= 23;
            checkMetrics(*this, env, txCount, 44, 23, 22, 257);

            env.close();
            // 23 + 25% = 28
            txCount -= 29;
            checkMetrics(*this, env, txCount, 56, 29, 28);

            // From 3 expected to 28 in 7 "fast" ledgers.

            // Close the ledger with a delay.
            env.close(env.now() + 5s, 10000ms);
            txCount -= 15;
            checkMetrics(*this, env, txCount, 56, 15, 14);

            // Close the ledger with a delay.
            env.close(env.now() + 5s, 10000ms);
            txCount -= 8;
            checkMetrics(*this, env, txCount, 56, 8, 7);

            // Close the ledger with a delay.
            env.close(env.now() + 5s, 10000ms);
            txCount -= 4;
            checkMetrics(*this, env, txCount, 56, 4, 3);

            // From 28 expected back down to 3 in 3 "slow" ledgers.

            // Confirm the minimum sticks
            env.close(env.now() + 5s, 10000ms);
            txCount -= 4;
            checkMetrics(*this, env, txCount, 56, 4, 3);

            BEAST_EXPECT(!txCount);
        }

        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "3"},
                    {Keys::kNormalConsensusIncreasePercent, "150"},
                    {Keys::kSlowConsensusDecreasePercent, "150"},
                    {Keys::kTargetTxnInLedger, "10"},
                    {Keys::kMaximumTxnPerAccount, "200"},
                }));
            auto const alice = Account("alice");

            checkMetrics(*this, env, 0, std::nullopt, 0, 3);
            env.fund(XRP(50000000), alice);

            fillQueue(env, alice);
            checkMetrics(*this, env, 0, std::nullopt, 4, 3);
            auto seqAlice = env.seq(alice);
            auto txCount = 43;
            for (int i = 0; i < txCount; ++i)
                env(noop(alice), Seq(seqAlice++), Ter(terQUEUED));
            checkMetrics(*this, env, txCount, std::nullopt, 4, 3);

            // Close a few ledgers successfully, so the limit grows

            env.close();
            // 4 + 150% = 10
            txCount -= 11;
            checkMetrics(*this, env, txCount, 20, 11, 10, 257);

            env.close();
            // 11 + 150% = 27
            txCount -= 28;
            checkMetrics(*this, env, txCount, 54, 28, 27);

            // From 3 expected to 28 in 7 "fast" ledgers.

            // Close the ledger with a delay.
            env.close(env.now() + 5s, 10000ms);
            txCount -= 4;
            checkMetrics(*this, env, txCount, 54, 4, 3);

            // From 28 expected back down to 3 in 3 "slow" ledgers.

            BEAST_EXPECT(!txCount);
        }
    }

    void
    testInLedgerSeq()
    {
        // Test the situation where a transaction with an account and
        // sequence that's in the queue also appears in the ledger.
        //
        // Normally this situation can only happen on a network
        // when a transaction gets validated by most of the network,
        // but one or more nodes have that transaction (or a different
        // transaction with the same sequence) queued.  And, yes, this
        // situation has been observed (rarely) in the wild.
        testcase("Sequence in queue and open ledger");
        using namespace jtx;

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));

        auto const alice = Account("alice");

        auto const queued = Ter(terQUEUED);

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // Create account
        env.fund(XRP(50000), noripple(alice));
        checkMetrics(*this, env, 0, std::nullopt, 1, 3);

        fillQueue(env, alice);
        checkMetrics(*this, env, 0, std::nullopt, 4, 3);

        // Queue a transaction
        auto const aliceSeq = env.seq(alice);
        env(noop(alice), queued);
        checkMetrics(*this, env, 1, std::nullopt, 4, 3);

        // Now, apply a (different) transaction directly
        // to the open ledger, bypassing the queue
        // (This requires calling directly into the open ledger,
        //  which won't work if unit tests are separated to only
        //  be callable via RPC.)
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            auto const tx = env.jt(noop(alice), Seq(aliceSeq), Fee(openLedgerCost(env)));
            auto const result = xrpl::apply(env.app(), view, *tx.stx, TapUnlimited, j);
            BEAST_EXPECT(isTesSuccess(result.ter) && result.applied);
            return result.applied;
        });
        // the queued transaction is still there
        checkMetrics(*this, env, 1, std::nullopt, 5, 3);

        // The next transaction should be able to go into the open
        // ledger, even though aliceSeq is queued.  In earlier incarnations
        // of the TxQ this would cause an assert.
        env(noop(alice), Seq(aliceSeq + 1), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 1, std::nullopt, 6, 3);
        // Now queue a couple more transactions to make sure
        // they succeed despite aliceSeq being queued
        env(noop(alice), Seq(aliceSeq + 2), queued);
        env(noop(alice), Seq(aliceSeq + 3), queued);
        checkMetrics(*this, env, 3, std::nullopt, 6, 3);

        // Now close the ledger. One of the queued transactions
        // (aliceSeq) should be dropped.
        env.close();
        checkMetrics(*this, env, 0, 12, 2, 6);
    }

    void
    testInLedgerTicket()
    {
        // Test the situation where a transaction with an account and
        // ticket that's in the queue also appears in the ledger.
        //
        // Although this situation has not (yet) been observed in the wild,
        // it is a direct analogy to the previous sequence based test.  So
        // there is no reason to not expect to see it in the wild.
        testcase("Ticket in queue and open ledger");
        using namespace jtx;

        Env env(*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}}));

        auto alice = Account("alice");

        auto const queued = Ter(terQUEUED);

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // Create account
        env.fund(XRP(50000), noripple(alice));
        checkMetrics(*this, env, 0, std::nullopt, 1, 3);

        // Create tickets
        std::uint32_t const tktSeq0{env.seq(alice) + 1};
        env(ticket::create(alice, 4));

        // Fill the queue so the next transaction will be queued.
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, std::nullopt, 4, 3);

        // Queue a transaction with a ticket.  Leave an unused ticket
        // on either side.
        env(noop(alice), ticket::Use(tktSeq0 + 1), queued);
        checkMetrics(*this, env, 1, std::nullopt, 4, 3);

        // Now, apply a (different) transaction directly
        // to the open ledger, bypassing the queue
        // (This requires calling directly into the open ledger,
        //  which won't work if unit tests are separated to only
        //  be callable via RPC.)
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            auto const tx = env.jt(noop(alice), ticket::Use(tktSeq0 + 1), Fee(openLedgerCost(env)));
            auto const result = xrpl::apply(env.app(), view, *tx.stx, TapUnlimited, j);
            BEAST_EXPECT(isTesSuccess(result.ter) && result.applied);
            return result.applied;
        });
        // the queued transaction is still there
        checkMetrics(*this, env, 1, std::nullopt, 5, 3);

        // The next (sequence-based) transaction should be able to go into
        // the open ledger, even though tktSeq0 is queued.  Note that this
        // sequence-based transaction goes in front of the queued
        // transaction, so the queued transaction is left in the queue.
        env(noop(alice), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 1, std::nullopt, 6, 3);

        // We should be able to do the same thing with a ticket that goes
        // if front of the queued transaction.  This one too will leave
        // the queued transaction in place.
        env(noop(alice), ticket::Use(tktSeq0 + 0), Fee(openLedgerCost(env)));
        checkMetrics(*this, env, 1, std::nullopt, 7, 3);

        // We have one ticketed transaction in the queue.  We should able
        // to add another to the queue.
        env(noop(alice), ticket::Use(tktSeq0 + 2), queued);
        checkMetrics(*this, env, 2, std::nullopt, 7, 3);

        // Here we try to force the queued transactions into the ledger by
        // adding one more queued (ticketed) transaction that pays enough
        // so fee averaging kicks in.  It doesn't work.  It only succeeds in
        // forcing just the one ticketed transaction into the ledger.
        //
        // The fee averaging functionality makes sense for sequence-based
        // transactions because if there are several sequence-based
        // transactions queued, the transactions in front must go into the
        // ledger before the later ones can go in.
        //
        // Fee averaging does not make sense with tickets.  Every ticketed
        // transaction is equally capable of going into the ledger independent
        // of all other ticket- or sequence-based transactions.
        env(noop(alice), ticket::Use(tktSeq0 + 3), Fee(XRP(10)));
        checkMetrics(*this, env, 2, std::nullopt, 8, 3);

        // Now close the ledger. One of the queued transactions
        // (the one with tktSeq0 + 1) should be dropped.
        env.close();
        checkMetrics(*this, env, 0, 16, 1, 8);
    }

    void
    testReExecutePreflight()
    {
        // The TxQ caches preflight results.  But there are situations where
        // that cache must become invalidated, like if amendments change.
        //
        // This test puts transactions into the TxQ and then enables an
        // amendment.  We won't really see much interesting here in the unit
        // test, but the code that checks for cache invalidation should be
        // exercised.  You can see that in improved code coverage,
        testcase("Re-execute preflight");
        using namespace jtx;

        Account const alice("alice");
        Account const bob("bob");
        Account const carol("carol");
        Account const daria("daria");
        Account const ellie("ellie");
        Account const fiona("fiona");

        static constexpr int kLedgersInQueue = 30;
        auto cfg = makeConfig(
            {
                {Keys::kMinimumTxnInLedgerStandalone, "1"},
                {Keys::kLedgersInQueue, std::to_string(kLedgersInQueue)},
                {Keys::kMaximumTxnPerAccount, "10"},
            },
            {{Keys::kAccountReserve, "1000"}, {Keys::kOwnerReserve, "50"}});

        auto& votingSection = cfg->section(Sections::kVoting);
        votingSection.set(
            Keys::kAccountReserve, std::to_string(cfg->fees.referenceFee.drops() * 100));

        votingSection.set(Keys::kReferenceFee, std::to_string(cfg->fees.referenceFee.drops()));

        Env env(*this, std::move(cfg));

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), daria);
        env.close();
        env.fund(XRP(10000), ellie);
        env.close();
        env.fund(XRP(10000), fiona);
        env.close();

        auto const metrics = env.app().getTxQ().getMetrics(*env.current());
        checkMetrics(*this, env, 0, kLedgersInQueue * metrics.txPerLedger, 0, 2);

        // Close ledgers until the amendments show up.
        int i = 0;
        for (i = 0; i <= 257; ++i)
        {
            env.close();
            if (!getMajorityAmendments(*env.closed()).empty())
                break;
        }
        auto expectedPerLedger = xrpl::detail::numUpVotedAmendments() + 1;
        checkMetrics(*this, env, 0, kLedgersInQueue * expectedPerLedger, 0, expectedPerLedger);

        // Now wait 2 weeks modulo 256 ledgers for the amendments to be
        // enabled.  Speed the process by closing ledgers every 80 minutes,
        // which should get us to just past 2 weeks after 256 ledgers.
        using namespace std::chrono_literals;
        auto const closeDuration = 80min;
        for (i = 0; i <= 255; ++i)
        {
            env.close(closeDuration);
        }

        auto const baseFee = env.current()->fees().base.drops();
        // We're very close to the flag ledger.  Fill the ledger.
        fillQueue(env, alice);
        checkMetrics(
            *this,
            env,
            0,
            kLedgersInQueue * expectedPerLedger,
            expectedPerLedger + 1,
            expectedPerLedger);

        // Fill everyone's queues.
        auto seqAlice = env.seq(alice);
        auto seqBob = env.seq(bob);
        auto seqCarol = env.seq(carol);
        auto seqDaria = env.seq(daria);
        auto seqEllie = env.seq(ellie);
        auto seqFiona = env.seq(fiona);

        // Use fees to guarantee order
        int txFee{static_cast<int>(baseFee * 9)};
        auto const prepareFee = [&](uint64_t multiplier) {
            return Fee(txFee - (multiplier * baseFee / 10));
        };

        uint64_t multiplier = 0;
        for (int i = 0; i < 10; ++i)
        {
            env(noop(alice), Seq(seqAlice++), prepareFee(++multiplier), Ter(terQUEUED));
            env(noop(bob), Seq(seqBob++), prepareFee(++multiplier), Ter(terQUEUED));
            env(noop(carol), Seq(seqCarol++), prepareFee(++multiplier), Ter(terQUEUED));
            env(noop(daria), Seq(seqDaria++), prepareFee(++multiplier), Ter(terQUEUED));
            env(noop(ellie), Seq(seqEllie++), prepareFee(++multiplier), Ter(terQUEUED));
            env(noop(fiona), Seq(seqFiona++), prepareFee(++multiplier), Ter(terQUEUED));
        }
        std::size_t expectedInQueue = multiplier;
        checkMetrics(
            *this,
            env,
            expectedInQueue,
            kLedgersInQueue * expectedPerLedger,
            expectedPerLedger + 1,
            expectedPerLedger);

        // The next close should cause the in-ledger amendments to change.
        // Alice's queued transactions have a cached PreflightResult
        // that resulted from running against the Rules in the previous
        // ledger.  Since the amendments change in this newest ledger
        // The TxQ must re-run preflight using the new rules.
        //
        // These particular amendments don't impact any of the queued
        // transactions, so we won't see any change in the transaction
        // outcomes.  But code coverage is affected.
        do
        {
            env.close(closeDuration);
            auto expectedInLedger = expectedInQueue;
            expectedInQueue =
                (expectedInQueue > expectedPerLedger + 2 ? expectedInQueue - (expectedPerLedger + 2)
                                                         : 0);
            expectedInLedger -= expectedInQueue;
            ++expectedPerLedger;
            checkMetrics(
                *this,
                env,
                expectedInQueue,
                kLedgersInQueue * expectedPerLedger,
                expectedInLedger,
                expectedPerLedger);
            {
                auto const expectedPerAccount = expectedInQueue / 6;
                auto const expectedRemainder = expectedInQueue % 6;
                BEAST_EXPECT(env.seq(alice) == seqAlice - expectedPerAccount);
                BEAST_EXPECT(
                    env.seq(bob) == seqBob - expectedPerAccount - (expectedRemainder > 4 ? 1 : 0));
                BEAST_EXPECT(
                    env.seq(carol) ==
                    seqCarol - expectedPerAccount - (expectedRemainder > 3 ? 1 : 0));
                BEAST_EXPECT(
                    env.seq(daria) ==
                    seqDaria - expectedPerAccount - (expectedRemainder > 2 ? 1 : 0));
                BEAST_EXPECT(
                    env.seq(ellie) ==
                    seqEllie - expectedPerAccount - (expectedRemainder > 1 ? 1 : 0));
                BEAST_EXPECT(
                    env.seq(fiona) ==
                    seqFiona - expectedPerAccount - (expectedRemainder > 0 ? 1 : 0));
            }
        } while (expectedInQueue > 0);
    }

    void
    testQueueFullDropPenalty()
    {
        // If...
        //   o The queue is close to full,
        //   o An account has multiple txs queued, and
        //   o That same account has a transaction fail
        // Then drop the last transaction for the account if possible.
        //
        // Verify that happens.
        testcase("Queue full drop penalty");
        using namespace jtx;

        // Because we're looking at a phenomenon that occurs when the TxQ
        // is at 95% capacity or greater, we need to have lots of entries
        // in the queue.  You can't even see 95% capacity unless there are
        // 20 entries in the queue.
        Account const alice("alice");
        Account const bob("bob");
        Account const carol("carol");
        Account const daria("daria");
        Account const ellie("ellie");
        Account const fiona("fiona");

        auto cfg = makeConfig({
            {Keys::kMinimumTxnInLedgerStandalone, "5"},
            {Keys::kLedgersInQueue, "5"},
            {Keys::kMaximumTxnPerAccount, "30"},
            {Keys::kMinimumQueueSize, "50"},
        });

        cfg->localLoadFeeUpdatesEnabled = false;
        Env env(*this, std::move(cfg));
        auto const baseFee = env.current()->fees().base.drops();

        // We'll be using fees to control which entries leave the queue in
        // which order.  There's no "lowFee" -- that's the default fee from
        // the unit test.
        int const medFee = baseFee * 10;
        int const hiFee = baseFee * 100;

        // The noripple is to reduce the number of transactions required to
        // fund the accounts.  There is no rippling in this test.
        env.fund(XRP(10000), noripple(alice, bob, carol, daria, ellie, fiona));
        env.close();

        // Get bob some tickets.
        std::uint32_t const bobTicketSeq = env.seq(bob) + 1;
        env(ticket::create(bob, 10));
        env.close();

        // Get the dropPenalty flag set on alice and bob by having one
        // of their transactions expire out of the queue.  To start out
        // alice fills the ledger.
        fillQueue(env, alice);
        checkMetrics(*this, env, 0, 50, 7, 6);

        // Now put a few transactions into alice's queue, including one that
        // will expire out soon.
        auto seqAlice = env.seq(alice);
        auto const seqSaveAlice = seqAlice;
        int feeDrops = baseFee * 4;
        env(noop(alice), Seq(seqAlice++), Fee(--feeDrops), LastLedgerSeq(7), Ter(terQUEUED));
        env(noop(alice), Seq(seqAlice++), Fee(--feeDrops), Ter(terQUEUED));
        env(noop(alice), Seq(seqAlice++), Fee(--feeDrops), Ter(terQUEUED));
        BEAST_EXPECT(env.seq(alice) == seqSaveAlice);

        // Similarly for bob, but bob uses tickets in his transactions.
        // The drop penalty works a little differently with tickets.
        env(noop(bob), ticket::Use(bobTicketSeq + 0), LastLedgerSeq(7), Ter(terQUEUED));
        env(noop(bob), ticket::Use(bobTicketSeq + 1), Fee(--feeDrops), Ter(terQUEUED));
        env(noop(bob), ticket::Use(bobTicketSeq + 2), Fee(--feeDrops), Ter(terQUEUED));

        // Fill the queue with higher fee transactions so alice's and
        // bob's transactions are stuck in the queue.
        auto seqCarol = env.seq(carol);
        auto seqDaria = env.seq(daria);
        auto seqEllie = env.seq(ellie);
        auto seqFiona = env.seq(fiona);
        feeDrops = medFee;
        for (int i = 0; i < 7; ++i)
        {
            env(noop(carol), Seq(seqCarol++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(daria), Seq(seqDaria++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(ellie), Seq(seqEllie++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(fiona), Seq(seqFiona++), Fee(--feeDrops), Ter(terQUEUED));
        }

        checkMetrics(*this, env, 34, 50, 7, 6);
        env.close();
        checkMetrics(*this, env, 26, 50, 8, 7);

        // Re-fill the queue so alice and bob stay stuck.
        feeDrops = medFee;
        for (int i = 0; i < 3; ++i)
        {
            env(noop(carol), Seq(seqCarol++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(daria), Seq(seqDaria++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(ellie), Seq(seqEllie++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(fiona), Seq(seqFiona++), Fee(--feeDrops), Ter(terQUEUED));
        }
        checkMetrics(*this, env, 38, 50, 8, 7);
        env.close();
        checkMetrics(*this, env, 29, 50, 9, 8);

        // One more time...
        feeDrops = medFee;
        for (int i = 0; i < 3; ++i)
        {
            env(noop(carol), Seq(seqCarol++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(daria), Seq(seqDaria++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(ellie), Seq(seqEllie++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(fiona), Seq(seqFiona++), Fee(--feeDrops), Ter(terQUEUED));
        }
        checkMetrics(*this, env, 41, 50, 9, 8);
        env.close();
        checkMetrics(*this, env, 29, 50, 10, 9);

        // Finally the stage is set.  alice's and bob's transactions expired
        // out of the queue which caused the dropPenalty flag to be set on
        // their accounts.
        //
        // This also means that alice has a sequence gap in her transactions,
        // and thus can't queue any more.
        env(noop(alice), Seq(seqAlice), Fee(hiFee), Ter(telCAN_NOT_QUEUE));

        // Once again, fill the queue almost to the brim.
        feeDrops = medFee;
        for (int i = 0; i < 4; ++i)
        {
            env(noop(carol), Seq(seqCarol++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(daria), Seq(seqDaria++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(ellie), Seq(seqEllie++), Fee(--feeDrops), Ter(terQUEUED));
            env(noop(fiona), Seq(seqFiona++), Fee(--feeDrops), Ter(terQUEUED));
        }
        env(noop(carol), Seq(seqCarol++), Fee(--feeDrops), Ter(terQUEUED));
        env(noop(daria), Seq(seqDaria++), Fee(--feeDrops), Ter(terQUEUED));
        env(noop(ellie), Seq(seqEllie++), Fee(--feeDrops), Ter(terQUEUED));
        checkMetrics(*this, env, 48, 50, 10, 9);

        // Now induce a fee jump which should cause all the transactions
        // in the queue to fail with telINSUF_FEE_P.
        for (int i = 0; i < 30; ++i)
        {
            env.app().getFeeTrack().raiseLocalFee();
        }

        // Now close the ledger, which will attempt to process alice's
        // and bob's queued transactions.
        //  o The _last_ transaction should be dropped from alice's queue.
        //  o The first failing transaction should be dropped from bob's queue.
        env.close();
        checkMetrics(*this, env, 46, 50, 0, 10);

        // Run the local fee back down.
        while (env.app().getFeeTrack().lowerLocalFee())
            ;

        // bob fills the ledger so it's easier to probe the TxQ.
        fillQueue(env, bob);
        checkMetrics(*this, env, 46, 50, 11, 10);

        // Before the close() alice had two transactions in her queue.
        // We now expect her to have one.  Here's the state of alice's queue.
        //
        //  0. The transaction that used to be first in her queue expired
        //     out two env.close() calls back.  That left a gap in alice's
        //     queue which has not been filled yet.
        //
        //  1. The first transaction in the queue failed to apply because
        //     of the sequence gap.  But it is retained in the queue.
        //
        //  2. The last (second) transaction in alice's queue was removed
        //     as "punishment"...
        //    a) For already having a transaction expire out of her queue, and
        //    b) For just now having a queued transaction fail on apply()
        //       because of the sequence gap.
        //
        // Verify that kNone of alice's queued transactions actually applied to
        // her account.
        BEAST_EXPECT(env.seq(alice) == seqSaveAlice);
        seqAlice = seqSaveAlice;

        // Verify that there's a gap at the front of alice's queue by
        // queuing another low fee transaction into that spot.
        env(noop(alice), Seq(seqAlice++), Fee(baseFee * 1.1), Ter(terQUEUED));

        // Verify that the first entry in alice's queue is still there
        // by trying to replace it and having that fail.
        env(noop(alice), Seq(seqAlice++), Ter(telCAN_NOT_QUEUE_FEE));

        // Verify that the last transaction in alice's queue was removed by
        // appending to her queue with a very low fee.
        env(noop(alice), Seq(seqAlice++), Ter(terQUEUED));

        // Before the close() bob had two transactions in his queue.
        // We now expect him to have one.  Here's the state of bob's queue.
        //
        //  0. The transaction that used to be first in his queue expired out
        //     two env.close() calls back.  That is how the dropPenalty flag
        //     got set on bob's queue.
        //
        //  1. Since bob's remaining transactions all have the same fee, the
        //     TxQ attempted to apply bob's second transaction to the ledger,
        //     but the fee was too low.  So the TxQ threw that transaction
        //     (not bob's last transaction) out of the queue.
        //
        //  2. The last of bob's transactions remains in the TxQ.

        // Verify that bob's first transaction was removed from the queue
        // by queueing another low fee transaction into that spot.
        env(noop(bob), ticket::Use(bobTicketSeq + 0), Fee(baseFee * 1.2), Ter(terQUEUED));

        // The following two TXs should consist of
        // - 1 tx that is queued
        // - 1 tx that cannot be queued.
        // There seems to be a bit of a race condition based on the raiseLocalFee above
        // that can produce a different result on Debian bookworm.
        // Ultimately we are wanting to check if exactly one of bob's txs is dropped penalized.
        auto const ter =
            env(noop(bob), ticket::Use(bobTicketSeq + 1), Fee(baseFee * 1.1), Ter(std::ignore))
                .ter();
        if (ter == terQUEUED)
        {
            env(noop(bob), ticket::Use(bobTicketSeq + 2), Ter(telCAN_NOT_QUEUE_FEE));
        }
        else
        {
            BEAST_EXPECT(ter == telCAN_NOT_QUEUE_FEE);
            env(noop(bob), ticket::Use(bobTicketSeq + 2), Fee(baseFee * 1.1), Ter(terQUEUED));
        }
    }

    void
    testCancelQueuedOffers()
    {
        testcase("Cancel queued offers");
        using namespace jtx;

        Account const alice("alice");
        auto const gw = Account("gw");
        auto const usd = gw["USD"];

        auto cfg = makeConfig({
            {Keys::kMinimumTxnInLedgerStandalone, "5"},
            {Keys::kLedgersInQueue, "5"},
            {Keys::kMaximumTxnPerAccount, "30"},
            {Keys::kMinimumQueueSize, "50"},
        });

        Env env(*this, std::move(cfg));

        // The noripple is to reduce the number of transactions required to
        // fund the accounts.  There is no rippling in this test.
        env.fund(XRP(100000), noripple(alice));
        env.close();

        {
            // ------- Sequence-based transactions -------
            fillQueue(env, alice);

            // Alice creates a couple offers
            auto const aliceSeq = env.seq(alice);
            env(offer(alice, usd(1000), XRP(1000)), Ter(terQUEUED));

            env(offer(alice, usd(1000), XRP(1001)), Seq(aliceSeq + 1), Ter(terQUEUED));

            // Alice creates transactions that cancel the first set of
            // offers, one through another offer, and one cancel
            env(offer(alice, usd(1000), XRP(1002)),
                Seq(aliceSeq + 2),
                Json(jss::OfferSequence, aliceSeq),
                Ter(terQUEUED));

            env(offerCancel(alice, aliceSeq + 1), Seq(aliceSeq + 3), Ter(terQUEUED));

            env.close();

            checkMetrics(*this, env, 0, 50, 4, 6);
        }

        {
            // ------- Ticket-based transactions -------

            // Alice creates some tickets
            auto const aliceTkt = env.seq(alice);
            env(ticket::create(alice, 6));
            env.close();

            fillQueue(env, alice);

            // Alice creates a couple offers using tickets, consuming the
            // tickets in reverse order
            auto const aliceSeq = env.seq(alice);
            env(offer(alice, usd(1000), XRP(1000)), ticket::Use(aliceTkt + 4), Ter(terQUEUED));

            env(offer(alice, usd(1000), XRP(1001)), ticket::Use(aliceTkt + 3), Ter(terQUEUED));

            // Alice creates a couple more transactions that cancel the first
            // set of offers, also in reverse order. This allows Alice to submit
            // a tx with a lower ticket value than the offer it's cancelling.
            // These transactions succeed because Ticket ordering is arbitrary
            // and it's up to the user to ensure they don't step on their own
            // feet.
            env(offer(alice, usd(1000), XRP(1002)),
                ticket::Use(aliceTkt + 2),
                Json(jss::OfferSequence, aliceTkt + 4),
                Ter(terQUEUED));

            env(offerCancel(alice, aliceTkt + 3), ticket::Use(aliceTkt + 1), Ter(terQUEUED));

            // Create a couple more offers using sequences
            env(offer(alice, usd(1000), XRP(1000)), Ter(terQUEUED));

            env(offer(alice, usd(1000), XRP(1001)), Seq(aliceSeq + 1), Ter(terQUEUED));

            // And try to cancel those using tickets
            env(offer(alice, usd(1000), XRP(1002)),
                ticket::Use(aliceTkt + 5),
                Json(jss::OfferSequence, aliceSeq),
                Ter(terQUEUED));

            env(offerCancel(alice, aliceSeq + 1), ticket::Use(aliceTkt + 6), Ter(terQUEUED));

            env.close();

            // The ticket transactions that didn't succeed or get queued succeed
            // this time because the tickets got consumed when the offers came
            // out of the queue
            checkMetrics(*this, env, 0, 50, 8, 7);
        }
    }

    void
    testZeroReferenceFee()
    {
        testcase("Zero reference fee");
        using namespace jtx;

        Account const alice("alice");
        auto const queued = Ter(terQUEUED);

        Env env(
            *this,
            makeConfig(
                {{Keys::kMinimumTxnInLedgerStandalone, "3"}},
                {
                    {Keys::kReferenceFee, "0"},
                    {Keys::kAccountReserve, "0"},
                    {Keys::kOwnerReserve, "0"},
                }));

        checkMetrics(*this, env, 0, std::nullopt, 0, 3);

        // ledgers in queue is 2 because of makeConfig
        auto const initQueueMax = initFee(env, 3, 2, 0, 0, 0);

        BEAST_EXPECT(env.current()->fees().base == 0);

        {
            auto const fee = env.rpc("fee");

            if (BEAST_EXPECT(fee.isMember(jss::result)) &&
                BEAST_EXPECT(!rpc::containsError(fee[jss::result])))
            {
                auto const& result = fee[jss::result];

                BEAST_EXPECT(result.isMember(jss::levels));
                auto const& levels = result[jss::levels];
                BEAST_EXPECT(
                    levels.isMember(jss::median_level) && levels[jss::median_level] == "128000");
                BEAST_EXPECT(
                    levels.isMember(jss::minimum_level) && levels[jss::minimum_level] == "256");
                BEAST_EXPECT(
                    levels.isMember(jss::open_ledger_level) &&
                    levels[jss::open_ledger_level] == "256");
                BEAST_EXPECT(
                    levels.isMember(jss::reference_level) && levels[jss::reference_level] == "256");

                auto const& drops = result[jss::drops];
                BEAST_EXPECT(drops.isMember(jss::base_fee) && drops[jss::base_fee] == "0");
                BEAST_EXPECT(drops.isMember(jss::median_fee) && drops[jss::median_fee] == "0");
                BEAST_EXPECT(drops.isMember(jss::minimum_fee) && drops[jss::minimum_fee] == "0");
                BEAST_EXPECT(
                    drops.isMember(jss::open_ledger_fee) && drops[jss::open_ledger_fee] == "0");
            }
        }

        checkMetrics(*this, env, 0, initQueueMax, 0, 3);

        // The noripple is to reduce the number of transactions required to
        // fund the accounts.  There is no rippling in this test.
        env.fund(XRP(100000), noripple(alice));

        checkMetrics(*this, env, 0, initQueueMax, 1, 3);

        env.close();

        checkMetrics(*this, env, 0, 6, 0, 3);

        fillQueue(env, alice);

        checkMetrics(*this, env, 0, 6, 4, 3);

        env(noop(alice), Fee(openLedgerCost(env)));

        checkMetrics(*this, env, 0, 6, 5, 3);

        auto aliceSeq = env.seq(alice);
        env(noop(alice), queued);

        checkMetrics(*this, env, 1, 6, 5, 3);

        env(noop(alice), Seq(aliceSeq + 1), Fee(10), queued);

        checkMetrics(*this, env, 2, 6, 5, 3);

        {
            auto const fee = env.rpc("fee");

            if (BEAST_EXPECT(fee.isMember(jss::result)) &&
                BEAST_EXPECT(!rpc::containsError(fee[jss::result])))
            {
                auto const& result = fee[jss::result];

                BEAST_EXPECT(result.isMember(jss::levels));
                auto const& levels = result[jss::levels];
                BEAST_EXPECT(
                    levels.isMember(jss::median_level) && levels[jss::median_level] == "128000");
                BEAST_EXPECT(
                    levels.isMember(jss::minimum_level) && levels[jss::minimum_level] == "256");
                BEAST_EXPECT(
                    levels.isMember(jss::open_ledger_level) &&
                    levels[jss::open_ledger_level] == "355555");
                BEAST_EXPECT(
                    levels.isMember(jss::reference_level) && levels[jss::reference_level] == "256");

                auto const& drops = result[jss::drops];
                BEAST_EXPECT(drops.isMember(jss::base_fee) && drops[jss::base_fee] == "0");
                BEAST_EXPECT(drops.isMember(jss::median_fee) && drops[jss::median_fee] == "0");
                BEAST_EXPECT(drops.isMember(jss::minimum_fee) && drops[jss::minimum_fee] == "0");
                BEAST_EXPECT(
                    drops.isMember(jss::open_ledger_fee) && drops[jss::open_ledger_fee] == "1389");
            }
        }

        env.close();

        checkMetrics(*this, env, 0, 10, 2, 5);
    }

    // Runs the "an inner is blocked by a foreign tx" batch/TxQ scenario at a
    // given referenceFee and checks the expected outcome. The scenario is
    // identical across calls; only the fee (and therefore the salt-dependent
    // cross-account ordering) differs, so each caller passes the expected
    // results and documents why they differ. See the call sites for the
    // per-fee narrative.
    //
    // Structure (same as case (5), so isSeqReady is reached, but
    // now alice already has a foreign regular tx at the front of her queue
    // ahead of the Batch's alice inner; when isInnerReady walks alice's
    // account it hits that foreign tx and returns false):
    //   - bob's regular   @bobSeq      pays carol XRP(1)
    //   - alice's foreign  @aliceSeq    pays carol XRP(10)
    //   - outer Batch      @bobSeq+1
    //       - inner bob    @bobSeq+2    pays carol XRP(100)
    //       - inner alice  @aliceSeq+1  pays carol XRP(1000)
    // Every value-moving tx pays carol a distinct magnitude, so carol's
    // balance delta uniquely identifies which of the four applied.
    void
    testBatchForeignBlockedInner(
        std::uint32_t referenceFee,
        std::uint32_t expectedBobSeqDelta,
        std::uint32_t expectedAliceSeqDelta,
        int expectedCarolReceivedXrp,
        bool bobInnerApplied,
        bool aliceInnerApplied)
    {
        using namespace jtx;

        auto cfg = makeConfig({
            {Keys::kMinimumTxnInLedgerStandalone, "2"},
            {Keys::kLedgersInQueue, "3"},
            {Keys::kMaximumTxnPerAccount, "10"},
        });
        cfg->fees.referenceFee = referenceFee;
        Env env(*this, std::move(cfg));

        BEAST_EXPECT(env.current()->fees().base == referenceFee);

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const filler = Account("filler");

        // can't be env.fund(XRP(10000), alice, bob, carol...); as TxQ settings changed.
        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        fillQueue(env, filler);

        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        auto const foreignFee = batchFee - env.current()->fees().base;
        auto const preAlice = env.balance(alice);
        auto const preBob = env.balance(bob);
        auto const preCarol = env.balance(carol);

        // bob's regular tx at the front of bob's queue. Its fee is lower than
        // the Batch but higher than alice's foreign tx below, so in byFee_
        // order it sits between them: Batch, bob's regular, alice's foreign.
        // bob's regular is processed before alice's foreign; when it applies
        // its account-successor is the Batch and feeNextIter points at alice's
        // foreign (lower fee than the Batch), so feeAllowsNext is true and
        // isSeqReady runs while alice's foreign tx still blocks
        // the alice inner.
        env(pay(bob, carol, XRP(1)), Seq(bobSeq), Fee(batchFee), Ter(terQUEUED));

        // A foreign regular tx at the front of alice's queue, ahead of the
        // Batch's alice inner. Lowest fee, so it is still in the queue when
        // isSeqReady runs.
        env(pay(alice, carol, XRP(10)), Seq(aliceSeq), Fee(foreignFee), Ter(terQUEUED));

        // Batch: outer bob@bobSeq+1 (high fee, skipped until bob's regular
        // applies), inner bob@bobSeq+2, inner alice@aliceSeq+1 (blocked by
        // alice's foreign regular@aliceSeq).
        env(batch::outer(bob, bobSeq + 1, batchFee * 8, tfAllOrNothing),
            batch::Inner(pay(bob, carol, XRP(100)), bobSeq + 2),
            batch::Inner(pay(alice, carol, XRP(1000)), aliceSeq + 1),
            batch::Sig(alice),
            Ter(terQUEUED));

        // The first close applies the outer Batch (and the two regular txs);
        // the second close is where the inners would apply (Batch inners only
        // apply once the outer is in a closed ledger). Whether they actually
        // apply depends on the salt-dependent ordering for this fee.
        env.close();
        env.close();

        BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
        BEAST_EXPECT(env.seq(bob) == bobSeq + expectedBobSeqDelta);
        BEAST_EXPECT(env.seq(alice) == aliceSeq + expectedAliceSeqDelta);

        // carol's delta is the sum of the magnitudes that applied, so it
        // uniquely pins down which txs ran.
        BEAST_EXPECT(env.balance(carol) == preCarol + XRP(expectedCarolReceivedXrp));

        // bob always pays his regular tx fee (batchFee), the outer Batch fee
        // (batchFee * 8) and the XRP(1) regular payment; he pays the XRP(100)
        // inner only if it applied. alice always pays her foreign regular tx
        // fee (foreignFee) and the XRP(10) regular payment; she pays the
        // XRP(1000) inner only if it applied. The inners carry no fee.
        BEAST_EXPECT(
            env.balance(bob) ==
            preBob - XRP(1) - drops(batchFee + batchFee * 8) -
                (bobInnerApplied ? XRP(100) : XRP(0)));
        BEAST_EXPECT(
            env.balance(alice) ==
            preAlice - XRP(10) - drops(foreignFee) - (aliceInnerApplied ? XRP(1000) : XRP(0)));
    }

    void
    testBatch()
    {
        using namespace jtx;
        using namespace std::chrono;
        testcase("batch");

        // A queued Batch needs two ledger closes to fully apply: the first
        // close processes the Batch from the open ledger and removes it from
        // the queue; the second close applies the inner transactions.

        // 1) Queue order: batch tx, then 2 regular txs.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active.
            fillQueue(env, filler);
            checkMetrics(*this, env, 0, 6, 3, 2);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);

            // Queue the Batch first. Outer at aliceSeq, inner txs at
            // aliceSeq + 1 and aliceSeq + 2.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(alice), aliceSeq + 2),
                Ter(terQUEUED));
            checkMetrics(*this, env, 1, 6, 3, 2);

            // Queue two regular txs behind the Batch (alice's next seqs).
            env(noop(alice), Seq(aliceSeq + 3), Ter(terQUEUED));
            env(noop(alice), Seq(aliceSeq + 4), Ter(terQUEUED));
            checkMetrics(*this, env, 3, 6, 3, 2);

            // The first close applies the outer Batch; the second applies its
            // inners (Batch inners only apply once the outer is in a closed
            // ledger).
            env.close();
            env.close();

            // All transactions have been applied and the queue is empty.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 5);
        }

        // 2) Queue order: 2 regular txs, then batch tx, then 2 regular txs
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active.
            fillQueue(env, filler);
            checkMetrics(*this, env, 0, 6, 3, 2);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);

            // Queue two regular txs first.
            env(noop(alice), Seq(aliceSeq + 0), Ter(terQUEUED));
            env(noop(alice), Seq(aliceSeq + 1), Ter(terQUEUED));
            checkMetrics(*this, env, 2, 6, 3, 2);

            // Queue the Batch behind them. Outer at aliceSeq + 2, inner txs at
            // aliceSeq + 3 and aliceSeq + 4.
            env(batch::outer(alice, aliceSeq + 2, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 3),
                batch::Inner(noop(alice), aliceSeq + 4),
                Ter(terQUEUED));
            checkMetrics(*this, env, 3, 6, 3, 2);

            // Queue two more regular txs behind the Batch.
            env(noop(alice), Seq(aliceSeq + 5), Ter(terQUEUED));
            env(noop(alice), Seq(aliceSeq + 6), Ter(terQUEUED));
            checkMetrics(*this, env, 5, 6, 3, 2);

            // The first close applies the outer Batch; the second applies its
            // inners (Batch inners only apply once the outer is in a closed
            // ledger).
            env.close();
            env.close();

            // All transactions have been applied and the queue is empty.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 7);
        }

        // 3) Multi-account Batch queued then applied successfully. The outer is
        //    alice's; the single inner is bob's.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active.
            fillQueue(env, filler);
            checkMetrics(*this, env, 0, 6, 3, 2);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);

            // Batch: outer alice, inner alice (aliceSeq + 1), inner bob (bobSeq).
            // bob is the only queued tx for bob's account.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(pay(bob, alice, XRP(1)), bobSeq),
                batch::Sig(bob),
                Ter(terQUEUED));
            checkMetrics(*this, env, 1, 6, 3, 2);

            // The first close applies the outer Batch; the second applies its
            // inners (Batch inners only apply once the outer is in a closed
            // ledger).
            env.close();
            env.close();

            // The Batch applied: alice's outer + both inners, bob's inner
            // included. Removing bob's inner emptied bob's queue entry.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 2);
            BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
        }

        // 4) Multi-account Batch that fails to queue all inners. The first
        //    inner (bob) queues, but the second inner (carol) fails during
        //    processInnerBatch (carol's inner carries a future sequence, so it
        //    is not runnable). The Batch reports carol's inner result.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const carol = Account("carol");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), carol);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active. Funding four
            // accounts raised txPerLedger, so fillQueue must be recomputed
            // against the live metrics (its loop already does this).
            fillQueue(env, filler);

            auto const& txQ = env.app().getTxQ();
            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const carolSeq = env.seq(carol);
            auto const batchFee = batch::calcBatchFee(env, 2, 2);
            auto const preTxCount = txQ.getMetrics(*env.current()).txCount;

            // carol's inner uses a future sequence (carolSeq + 5), leaving a
            // gap so it cannot be queued. bob's inner uses the correct next
            // sequence and queues first.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(pay(bob, alice, XRP(1)), bobSeq),
                batch::Inner(pay(carol, alice, XRP(1)), carolSeq + 5),
                batch::Sig(bob, carol),
                Ter(terPRE_SEQ));

            // The Batch was rolled back: nothing remains queued, including
            // the outer and bob's inner that were queued before carol's
            // inner failed.
            BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty());
            BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());
            BEAST_EXPECT(txQ.getAccountTxs(carol.id()).empty());
            BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == preTxCount);
        }

        // 5) reach isSeqReady via eraseAndAdvance.
        //    bob's queue: a regular tx (low fee, front), then the outer
        //    Batch bob seq+1 (high fee). Because bob's regular is first in bob's
        //    account, the higher-fee Batch is *skipped* by the accept loop
        //    until bob's regular applies. When bob's regular applies,
        //    eraseAndAdvance resolves bob's account-successor to the Batch,
        //    and (bob's regular being the lowest fee => feeNextIter == end())
        //    feeAllowsNext is true, so isSeqReady runs
        //    isInnerReady on each inner.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const preAlice = env.balance(alice);
            auto const preBob = env.balance(bob);

            // bob's regular tx at the front of bob's queue, paying the lowest
            // fee so it is the last entry in byFee_ (=> feeNextIter == end()
            // after it applies).
            env(noop(bob), Seq(bobSeq), Fee(batchFee), Ter(terQUEUED));

            // Batch: outer bob@bobSeq+1 (high fee => front of byFee_, but
            // skipped because bob's regular@bobSeq is first for bob), inner
            // bob@bobSeq+2, inner alice@aliceSeq. alice's inner is first in
            // alice's account, so every inner is runnable and the Batch is
            // "first in account".
            env(batch::outer(bob, bobSeq + 1, batchFee * 8, tfAllOrNothing),
                batch::Inner(noop(bob), bobSeq + 2),
                batch::Inner(noop(alice), aliceSeq),
                batch::Sig(alice),
                Ter(terQUEUED));

            // The first close applies the outer Batch (and bob's regular tx);
            // the second applies its inners (Batch inners only apply once the
            // outer is in a closed ledger).
            env.close();
            env.close();

            // The Batch and both regular txs applied. On bob's account:
            // regular@bobSeq, outer Batch@bobSeq+1, inner@bobSeq+2 => seq += 3.
            // On alice's account: only the alice inner@aliceSeq => seq += 1.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(bob) == bobSeq + 3);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);

            // bob paid the regular tx fee (batchFee) plus the outer Batch fee
            // (batchFee * 8). alice's inner is a noop carrying no fee, so
            // alice's balance is unchanged.
            BEAST_EXPECT(env.balance(bob) == preBob - drops(batchFee + batchFee * 8));
            BEAST_EXPECT(env.balance(alice) == preAlice);
        }

        // 6) An inner is blocked by a foreign tx, at referenceFee == 10.
        //    Same structure as (5) so isSeqReady is reached, but
        //    now alice already has a foreign regular tx at the front of her
        //    queue (aliceSeq), ahead of the Batch's alice inner (aliceSeq+1).
        //    When isInnerReady walks alice's account it hits that foreign tx
        //    (parentTx is null, and it is not this Batch's outer), so it
        //    returns false.
        //
        //    This case is sensitive to the reference fee: the fee determines
        //    every transaction's sfFee, hence its id, hence the closed-ledger
        //    hash that becomes the next CanonicalTXSet salt, and the
        //    cross-account application order is keyed on account ^ salt_. At
        //    referenceFee == 10 the salt orders the entries so that all four
        //    txs apply: bob += 3 (regular + outer + inner), alice += 2 (foreign
        //    + inner), and carol receives 1 + 10 + 100 + 1000 = 1111 XRP. We
        //    pin the fee so the outcome is deterministic regardless of the
        //    build's UNIT_TEST_REFERENCE_FEE. Case (7) is the same scenario at a
        //    fee where the salt reorders the entries and the inners are skipped.
        testBatchForeignBlockedInner(
            10 /*referenceFee*/,
            3 /*bob seq delta*/,
            2 /*alice seq delta*/,
            1111 /*carol receives XRP*/,
            true /*bob inner applied*/,
            true /*alice inner applied*/);

        // 7) Identical scenario to case (6) but at referenceFee == 400 instead
        //    of 10. Only the fee differs, which changes every transaction's
        //    sfFee, hence its id, hence the closed-ledger hash, hence the
        //    CanonicalTXSet salt (salt_ = parent ledger hash); cross-account
        //    order is keyed on account ^ salt_. Under this salt the entries
        //    reorder so that the Batch's inners are *not* applied at all: only
        //    the fee-bearing outer Batch and the two regular txs apply.
        //
        //    The divergence is a function of the exact transaction content, not
        //    of the fee alone: sweeping referenceFee across many values with
        //    these payments, some fees apply all four txs (like case (6)) and
        //    some skip both inners. 400 is one of the fees that skips (the CI
        //    fee 500 happens to apply everything with this content). We pin 400
        //    so the skip reproduces deterministically regardless of the build's
        //    UNIT_TEST_REFERENCE_FEE. Results differ from case (6): bob += 2
        //    (regular + outer, no inner@bobSeq+2), alice += 1 (foreign only, no
        //    inner@aliceSeq+1), and carol receives only 1 + 10 = 11 XRP.
        testBatchForeignBlockedInner(
            400 /*referenceFee*/,
            2 /*bob seq delta*/,
            1 /*alice seq delta*/,
            11 /*carol receives XRP*/,
            false /*bob inner applied*/,
            false /*alice inner applied*/);

        // 8) tryClearAccountQueueUpThruTx must refuse to "clear through" a
        //    queued Batch inner tx. A Batch (outer alice) queues
        //    a bob inner at bobSeq. Then a high-fee, escalated regular tx is
        //    submitted for bob at bobSeq+1: this is not bob's next account
        //    sequence, so it builds a multiTxn (the gap at bobSeq is filled by
        //    the queued inner) and, paying more than the required fee level,
        //    reaches tryClearAccountQueueUpThruTx. Walking [bobSeq, bobSeq+1)
        //    it finds the inner (parentTx set) and returns telINSUF_FEE_P
        //    instead of clearing the queue through it.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active (requiredFeeLevel
            // above the base level).
            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const baseFee = env.current()->fees().base;
            auto const preAlice = env.balance(alice);
            auto const preBob = env.balance(bob);

            // Batch: outer alice@aliceSeq, inner alice@aliceSeq+1, inner
            // bob@bobSeq. bob's only queued entry is the inner at bobSeq.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(pay(bob, alice, XRP(1)), bobSeq),
                batch::Sig(bob),
                Ter(terQUEUED));

            // Submit a regular tx for bob at bobSeq+1 (not bob's next account
            // seq -> multiTxn; the gap at bobSeq is the queued inner) paying a
            // large fee so it exceeds the required fee level and reaches
            // tryClearAccountQueueUpThruTx. The bob inner in front of it is a
            // Batch inner (parentTx set), so the clear-through is refused
            // and the tx is queued instead.
            auto const bobFee = baseFee * 3000;
            auto const bobRegular = env.jt(noop(bob), Seq(bobSeq + 1), Fee(bobFee), Ter(terQUEUED));
            env(bobRegular);

            // The first close applies the outer Batch (and bob's regular tx);
            // the second applies its inners (Batch inners only apply once the
            // outer is in a closed ledger).
            env.close();
            env.close();

            // The Batch applied (alice outer@aliceSeq, alice inner@aliceSeq+1,
            // bob inner@bobSeq) and bob's regular@bobSeq+1 applied afterwards.
            // On alice's account seq += 2; on bob's account seq += 2 (inner +
            // regular).
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 2);
            BEAST_EXPECT(env.seq(bob) == bobSeq + 2);

            // alice paid the outer Batch fee (batchFee) and received XRP(1)
            // from bob's inner payment. bob paid XRP(1) (inner payment) plus
            // his regular tx fee (bobFee); the inner itself carries no fee.
            BEAST_EXPECT(env.balance(alice) == preAlice + XRP(1) - drops(batchFee));
            BEAST_EXPECT(env.balance(bob) == preBob - XRP(1) - drops(bobFee));
        }

        // 9) A regular transaction can't replace a queued outer Batch.
        //    A Batch is queued at alice@aliceSeq. A regular CredentialCreate is
        //    then submitted at the same account/sequence, paying more than the
        //    Batch's fee level plus the retry bump. The replacement is refused
        //    with telCAN_NOT_QUEUE; the Batch applies and no credential is
        //    created.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const subject = Account("subject");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), subject);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active.
            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            auto const baseFee = env.current()->fees().base;
            std::string const credType = "abcde";

            // Queue an outer Batch (alice) at aliceSeq with two alice inners.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(alice), aliceSeq + 2),
                Ter(terQUEUED));

            // Submit a regular CredentialCreate at aliceSeq. The queued Batch
            // paid batchFee against its own (batchFee) base fee, so its stored
            // fee level is kBaseLevel. baseFee * 2 clears the retry bump while
            // staying below the open-ledger fee level (so it would queue and
            // replace rather than apply directly).
            // alice is the credential issuer (so the CredentialCreate is
            // submitted by alice, at aliceSeq); subject is the other account.
            env(credentials::create(subject, alice, credType),
                Seq(aliceSeq),
                Fee(baseFee * 2),
                Ter(telCAN_NOT_QUEUE));

            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == 3);
            for (int i = 0; i < 4; ++i)
                env.close();

            // The Batch applied (not the CredentialCreate): alice's account
            // advanced past the outer and both inners, and no credential exists.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
            BEAST_EXPECT(env.le(credentials::keylet(subject, alice, credType)) == nullptr);
        }

        // 10) A queued Batch inner transaction cannot be replaced.
        //    A Batch is queued whose inner sits at alice@aliceSeq+1. A regular
        //    transaction is then submitted at alice@aliceSeq+1 paying a large
        //    fee. Because the queued entry there is a Batch inner (parentTx
        //    set), the replacement is refused with telCAN_NOT_QUEUE.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            auto const baseFee = env.current()->fees().base;

            // Queue an outer Batch (alice) at aliceSeq; its inners sit at
            // aliceSeq+1 and aliceSeq+2.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(alice), aliceSeq + 2),
                Ter(terQUEUED));

            // Attempt to replace the inner at aliceSeq+1 with a regular tx
            // paying a fee above the retry bump but below the open-ledger fee
            // level (so it reaches the queue-replacement path rather than
            // applying directly). The target is a Batch inner (parentTx set),
            // so replacement is refused.
            env(noop(alice), Seq(aliceSeq + 1), Fee(baseFee * 2), Ter(telCAN_NOT_QUEUE));
        }

        // 11) a Batch inner cannot replace a queued transaction.
        //     A regular tx is queued at bob@bobSeq. A Batch is then submitted
        //     whose bob inner sits at bob@bobSeq. The inner attempts to replace
        //     bob's queued tx, which is refused with telCAN_NOT_QUEUE; this
        //     fails the whole Batch, which the outer surfaces as
        //     telCAN_NOT_QUEUE.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);

            // Queue a regular tx at bob@bobSeq.
            env(noop(bob), Seq(bobSeq), Ter(terQUEUED));

            // Submit a Batch (outer alice) whose bob inner sits at bob@bobSeq,
            // colliding with bob's queued regular tx. The inner cannot replace
            // it, so the Batch fails as telCAN_NOT_QUEUE.
            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(bob), bobSeq),
                batch::Sig(bob),
                Ter(telCAN_NOT_QUEUE));
        }

        // 12) Full-queue eviction must not select a Batch inner tx.
        //     When the queue is full and a higher-fee tx arrives from another
        //     account, processQueueIsFull() evicts the last (highest-seq) tx of
        //     the cheapest account via byFee_.iterator_to(). Batch inner txs are
        //     never inserted into byFee_, so if the cheapest account's
        //     highest-seq entry is a Batch inner, iterator_to() on it would be
        //     undefined behavior. Here bob is the cheapest account, with a
        //     low-fee regular tx at bobSeq and a Batch inner at bobSeq+1 (its
        //     highest seq). The inner can't be evicted, and dropping bob's
        //     regular tx at bobSeq instead would leave the inner behind a
        //     sequence gap, so bob is skipped and the next cheapest account
        //     (alice, whose last entry is a regular tx) is evicted from.
        //     maxSize_ = max(2 * 3, 6) = 6.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                    {Keys::kMinimumQueueSize, "6"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const carol = Account("carol");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), carol);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active and subsequent txs
            // are queued rather than applied directly.
            fillQueue(env, filler);

            auto const baseFee = env.current()->fees().base;
            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const carolSeq = env.seq(carol);

            // bob's low-fee regular tx at bobSeq: it is the cheapest entry in
            // byFee_, so bob's account is chosen as the eviction target
            // (endAccount).
            env(noop(bob), Seq(bobSeq), Fee(baseFee), Ter(terQUEUED));

            // A Batch (outer alice) whose bob inner sits at bobSeq+1, one past
            // bob's regular tx, so it becomes bob's highest-seq entry. The inner
            // lives only in byAccount_ (never in byFee_); the outer pays a high
            // fee so it sits at the front of byFee_.
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            env(batch::outer(alice, aliceSeq, batchFee * 8, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(bob), bobSeq + 1),
                batch::Sig(bob),
                Ter(terQUEUED));

            // Top the queue up with higher-fee alice txs (behind the Batch)
            // until byFee_ is full (maxSize_ == 6). bob's regular tx stays the
            // cheapest byFee_ entry.
            auto const missing = static_cast<std::uint32_t>(
                6 -
                std::min<std::size_t>(6, env.app().getTxQ().getMetrics(*env.current()).txCount));
            for (std::uint32_t i = 0; i < missing; ++i)
                env(noop(alice), Seq(aliceSeq + 2 + i), Fee(baseFee * 2), Ter(terQUEUED));
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 6);

            auto const preAliceQueue = env.app().getTxQ().getAccountTxs(alice.id()).size();

            // A high-fee tx from carol triggers processQueueIsFull(). The
            // cheapest account (bob) has a Batch inner at its highest seq
            // (bobSeq+1), so bob is skipped, and alice's last regular tx is
            // evicted instead.
            env(noop(carol), Seq(carolSeq), Fee(baseFee * 100), Ter(terQUEUED));

            // bob keeps both entries without a gap; alice lost her last tx.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 6);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(carol.id()).size() == 1);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == preAliceQueue - 1);
            auto const bobQueue = env.app().getTxQ().getAccountTxs(bob.id());
            if (!BEAST_EXPECT(bobQueue.size() == 2))
                return;
            BEAST_EXPECT(bobQueue.front().seqProxy == SeqProxy::rawSequence(bobSeq));
            BEAST_EXPECT(bobQueue.back().seqProxy == SeqProxy::rawSequence(bobSeq + 1));
        }

        // 13) A directly-applied regular tx consumes the sequence occupied by
        //     a queued tfAllOrNothing Batch inner. That inner (and therefore the
        //     whole Batch) can no longer apply, so TxQ removes the entire parent
        //     Batch from the queue (see testBatchInnerConsumed for other modes). This exercises
        //     TxQ::removeFromByFee(), which must not call byFee_.iterator_to() on a Batch inner
        //     (never present in byFee_) -- doing so is undefined behavior and crashes.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                    {Keys::kMinimumQueueSize, "6"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // Fill the open ledger so escalation is active.
            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);

            // Queue a Batch: outer alice@aliceSeq, inner alice@aliceSeq+1,
            // inner bob@bobSeq. The bob inner lives only in byAccount_ (never
            // byFee_); only the outer Batch is inserted into byFee_.
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            env(batch::outer(alice, aliceSeq, batchFee * 8, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(bob), bobSeq),
                batch::Sig(bob),
                Ter(terQUEUED));

            // alice holds the outer Batch plus its own inner; bob holds the
            // inner at bobSeq.
            auto const txCountWithBatch = env.app().getTxQ().getMetrics(*env.current()).txCount;
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == 2);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(bob.id()).size() == 1);

            // bob submits a regular tx at bobSeq paying the open-ledger fee, so
            // it applies directly to the open ledger. Consuming bobSeq
            // invalidates the queued bob Batch inner, so TxQ removes the whole
            // parent Batch via removeFromByFee().
            env(noop(bob), Seq(bobSeq), Fee(openLedgerCost(env)), Ter(tesSUCCESS));

            // The parent Batch (outer + both inners) is gone: only the outer
            // counted in byFee_, so txCount drops by exactly one, and neither
            // alice nor bob has a remaining queued entry.
            BEAST_EXPECT(
                env.app().getTxQ().getMetrics(*env.current()).txCount == txCountWithBatch - 1);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).empty());
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(bob.id()).empty());
        }
    }

    // Exercises the account-ordering gate that TxQ::accept and
    // TxQ::eraseAndAdvance share (TxQApplyImpl::isSeqReady). Unlike testBatch()
    // case (5)-(7) - which force the predicate to run from eraseAndAdvance by
    // placing a same-account regular tx ahead of the Batch - these cases drive
    // the *accept loop-head* admission of a Batch and cover the ticket-aware
    // branches of the predicate.
    void
    testBatchAcceptOrder()
    {
        using namespace jtx;
        testcase("batch accept order");

        // A queued Batch is admitted through the same account-ordering gate,
        // TxQApplyImpl::isSeqReady, that TxQ::accept evaluates at its loop head.

        // 1) Loop-head hold: a Batch whose outer is first on its own account,
        //    but one of whose inner txs runs on a foreign account that has an
        //    earlier sequence tx queued ahead of that inner, must NOT be
        //    admitted-then-discarded. At the accept loop head TxQ::accept
        //    reaches the high-fee outer Batch first; isSeqReady walks the alice
        //    inner's account, finds alice's foreign regular tx ahead of it
        //    (sequence order), and returns false, so the Batch is held instead
        //    of applying with its inner txs silently dropped.
        //
        //    The hold and the eventual apply happen within the *same* ledger
        //    close. TxQ::accept walks byFee_ once, highest fee first: after the
        //    Batch is held the lower-fee foreign tx is reached and applied in
        //    the same pass. Draining it calls TxQ::eraseAndAdvance, which - on
        //    seeing that the erased tx's account successor is a Batch inner -
        //    returns the parent Batch entry (this is the re-apply point; not a
        //    loop restart from byFee_.begin()), so the next loop iteration
        //    re-evaluates the now-unblocked Batch and applies it. bob therefore
        //    advances by exactly one across the closes.
        //
        //    Whether the inner txs ultimately survive depends on the validated
        //    ledger's cross-account apply order (keyed on account ^ salt_,
        //    salt_ = parent ledger hash) and is not asserted; the fee/salt
        //    independent invariants are that the queue fully drains, the outer
        //    Batch applied exactly once, and alice's foreign blocker applied.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const carol = Account("carol");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), carol);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const carolSeq = env.seq(carol);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const baseFee = env.current()->fees().base;

            // A foreign regular tx at the front of alice's queue, ahead of the
            // Batch's alice inner (aliceSeq+1). Lowest fee, so it is still queued
            // (not yet drained) when the higher-fee Batch is evaluated at the
            // accept loop head.
            env(pay(alice, carol, XRP(10)), Seq(aliceSeq), Fee(batchFee - baseFee), Ter(terQUEUED));

            // Batch: outer bob@bobSeq (highest fee, so it is the first byFee_
            // entry and is first on bob's own account => ready at the accept loop
            // head), inner carol@carolSeq (unblocked), inner alice@aliceSeq+1
            // (blocked by alice's foreign regular@aliceSeq). isSeqReady walks
            // alice's queue, finds the foreign blocker, and holds the Batch
            // instead of admitting-then-discarding it.
            env(batch::outer(bob, bobSeq, batchFee * 8, tfAllOrNothing),
                batch::Inner(pay(carol, bob, XRP(1)), carolSeq),
                batch::Inner(pay(alice, bob, XRP(2)), aliceSeq + 1),
                batch::Sig(alice, carol),
                Ter(terQUEUED));

            // Close enough ledgers for the queue to fully drain.
            env.close();
            env.close();
            env.close();
            env.close();

            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
            BEAST_EXPECT(env.seq(alice) >= aliceSeq + 1);
        }

        // 2) Loop-head admission of a Batch submitted on a *ticket*. The outer
        //    Batch uses a ticket, so it is not the lowest-SeqProxy entry on its
        //    account (a queued sequence tx sorts before it), yet isSeqReady must
        //    treat it as ready because tickets apply in any order. The Batch and
        //    its inners apply.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // alice creates two tickets; the Batch outer will run on the first.
            std::uint32_t const aliceTicket{env.seq(alice) + 1};
            env(ticket::create(alice, 2));
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const baseFee = env.current()->fees().base;
            auto const preBob = env.balance(bob);

            // A sequence-based regular tx at alice's next sequence sits at the
            // front of alice's account (SeqProxy sorts sequences before
            // tickets). It pays a lower fee than the Batch.
            env(noop(alice), Seq(aliceSeq), Fee(batchFee - baseFee), Ter(terQUEUED));

            // Batch outer runs on alice's ticket (sorts after aliceSeq), inner
            // bob@bobSeq, inner alice on the second ticket. Even though the
            // ticketed outer is not the front entry of alice's account,
            // isSeqReady returns true for a ticket candidate, so the Batch is
            // admitted at the loop head.
            env(batch::outer(alice, 0, batchFee * 8, tfAllOrNothing),
                batch::Inner(pay(bob, alice, XRP(1)), bobSeq),
                batch::Inner(noop(alice), 0, aliceTicket + 1),
                ticket::Use(aliceTicket),
                batch::Sig(bob),
                Ter(terQUEUED));

            env.close();
            env.close();

            // Everything applied: alice's regular@aliceSeq, the ticketed outer
            // Batch, its two inners; bob's inner@bobSeq.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
            // bob's inner paid alice XRP(1) (bob inner carries no fee).
            BEAST_EXPECT(env.balance(bob) == preBob - XRP(1));
        }

        // 3) Loop-head admission exercising the positive
        //    "continue-past-same-batch" branch of isInnerReady. A Batch has two
        //    sequence-based inners on the *same* foreign account
        //    (alice@aliceSeq and alice@aliceSeq+1). When isSeqReady walks
        //    alice's account for the aliceSeq+1 inner, the only entry ahead of
        //    it is the aliceSeq inner, which belongs to this same Batch
        //    (parentTx == this outer). isInnerReady skips that same-batch
        //    predecessor (the "continue" branch) instead of treating it as a
        //    foreign blocker, so the inner is ready. With no foreign tx ahead of
        //    either inner the Batch applies. No foreign account interleaves with
        //    the inners, so the outcome is salt independent.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const batchFee = batch::calcBatchFee(env, 1, 2);
            auto const preBob = env.balance(bob);

            // Batch: outer bob@bobSeq (highest fee => first byFee_ entry and
            // first on bob's own account, so ready at the accept loop head),
            // inner alice@aliceSeq, inner alice@aliceSeq+1. The second alice
            // inner's only predecessor is the first alice inner, which is part
            // of this same Batch, so isInnerReady walks past it and the Batch is
            // ready.
            env(batch::outer(bob, bobSeq, batchFee * 8, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Sig(alice),
                Ter(terQUEUED));

            env.close();
            env.close();

            // Everything applied: the outer Batch on bob, both alice inners.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 2);
            // bob paid only the outer Batch fee; alice's inners are noops.
            BEAST_EXPECT(env.balance(bob) == preBob - drops(batchFee * 8));
        }

        // 4) Ticketed account successor resolved through eraseAndAdvance, on a
        //    single account. A sequence-based regular tx sits at the front of
        //    alice's queue (lowest fee => last in byFee_). Behind it, on a
        //    ticket, is a Batch outer. When the regular applies, eraseAndAdvance
        //    resolves alice's account successor to the ticketed Batch outer;
        //    because a ticket candidate is sequence-ready in any order,
        //    isSeqReady returns true and the successor Batch is admitted in the
        //    same pass (useAccountNext jumps to it). Only alice is involved, so
        //    the outcome is salt independent.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            // alice creates three tickets: the Batch outer runs on the first,
            // its two inners on the second and third.
            std::uint32_t const aliceTicket{env.seq(alice) + 1};
            env(ticket::create(alice, 3));
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            auto const baseFee = env.current()->fees().base;
            auto const preAlice = env.balance(alice);

            // alice's sequence-based regular tx at the front of her account
            // (SeqProxy sorts sequences before tickets), paying the lowest fee
            // so it is the last byFee_ entry (feeNextIter == end() once it
            // applies).
            env(noop(alice), Seq(aliceSeq), Fee(batchFee - baseFee), Ter(terQUEUED));

            // Ticketed outer Batch (sorts after aliceSeq on alice's account),
            // both inners on alice's remaining tickets. When the regular
            // applies, eraseAndAdvance points alice's successor at this ticketed
            // outer and isSeqReady treats the ticket candidate as ready.
            env(batch::outer(alice, 0, batchFee * 8, tfAllOrNothing),
                batch::Inner(noop(alice), 0, aliceTicket + 1),
                batch::Inner(noop(alice), 0, aliceTicket + 2),
                ticket::Use(aliceTicket),
                Ter(terQUEUED));

            env.close();
            env.close();

            // alice's regular, the ticketed outer Batch and its two inners all
            // applied.
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
            // Only the regular consumed a sequence; the outer and both inners
            // ran on tickets, so alice's account sequence advanced by one.
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
            // alice paid the regular fee plus the outer Batch fee; the inners
            // are noops.
            BEAST_EXPECT(
                env.balance(alice) == preAlice - drops((batchFee - baseFee) + batchFee * 8));
        }

        // Cases intentionally not implemented here (would require core changes
        // or are unreachable as observable behavior):
        //
        // C1) A foreign sequence tx interleaved *between* two same-batch inners
        //     on one account (inner@n, foreign@n+1, inner@n+2). This is a
        //     deadlock rather than an observable hold: the inner@n sits at the
        //     front of that account in byAccount_, so the sandwiched foreign@n+1
        //     is never front-of-account and can never drain, and the Batch
        //     stays blocked forever. The "held, then applies once the blocker
        //     clears" outcome is therefore unreachable, and asserting
        //     isInnerReady == false directly would need predicate access.
        //
        // E1) A direct unit test of isSeqReady's optional-parameter equivalence
        //     (calling the predicate once for true and once for false). This is
        //     impossible without core changes: isSeqReady is a static method of
        //     TxQApplyImpl (declared only in TxQ.cpp), its parameters are
        //     private nested types of TxQ (AccountMap/MaybeTx/TxQAccount), and
        //     TxQ's only friend is TxQApplyImpl. Exposing it would require a
        //     public test hook plus friending the test.
    }

    // Helper for testBatchReplacement. Enables fee escalation, queues an entry
    // at alice@aliceSeq (a simple payment or an entire Batch, selected by
    // replacedIsBatch), then submits an incoming Batch (outer alice) at the
    // same aliceSeq paying enough to replace it. A Batch can't replace a
    // queued tx, so it is refused and the queued entry stays and applies.
    //
    // Every value-moving payment sends a distinct magnitude to dest, so dest's
    // balance delta uniquely identifies which txs applied:
    //   queued simple pay           -> 0.1 XRP
    //   incoming inner alice        -> 1 XRP
    //   incoming inner bob          -> 10 XRP
    //   queued Batch inner (first)  -> 100 XRP
    //   queued Batch inner (second) -> 1000 XRP
    void
    testBatchReplacementCase(bool replacedIsBatch)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const filler = Account("filler");
        auto const dest = Account("dest");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();
        env.fund(XRP(10000), dest);
        env.close();

        // Fill the open ledger so escalation is active and later txs queue.
        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const preDest = env.balance(dest);

        // Queue the entry that the incoming Batch will replace at aliceSeq, and
        // remember its (outer) id.
        if (replacedIsBatch)
        {
            // A Batch whose outer sits at aliceSeq; its two inners pay dest 100
            // and 1000 XRP.
            auto const replacedFee = batch::calcBatchFee(env, 0, 2);
            env(batch::outer(alice, aliceSeq, replacedFee, tfAllOrNothing),
                batch::Inner(pay(alice, dest, XRP(100)), aliceSeq + 1),
                batch::Inner(pay(alice, dest, XRP(1000)), aliceSeq + 2),
                Ter(terQUEUED));
        }
        else
        {
            // A single low-fee payment of 0.1 XRP to dest.
            env(pay(alice, dest, XRP(0.1)), Seq(aliceSeq), Ter(terQUEUED));
        }
        auto const replacedQueue = txQ.getAccountTxs(alice.id());
        if (!BEAST_EXPECT(!replacedQueue.empty()))
            return;
        auto const replacedId = replacedQueue.front().txn->getTransactionID();

        // The incoming Batch (outer alice) is submitted at the same aliceSeq,
        // paying a fee above the retry bump but below the open-ledger fee level
        // (so it reaches the queue-replacement path). Its inners pay dest 1
        // (alice) and 10 (bob) XRP.
        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        env(batch::outer(alice, aliceSeq, drops(batchFee * 2), tfAllOrNothing),
            batch::Inner(pay(alice, dest, XRP(1)), aliceSeq + 1),
            batch::Inner(pay(bob, dest, XRP(10)), bobSeq),
            batch::Sig(bob),
            Ter(telCAN_NOT_QUEUE));

        // The queued entry is intact: a simple tx has one entry, a Batch has its
        // outer plus two inners. Nothing was queued for bob.
        auto const aliceQueue = txQ.getAccountTxs(alice.id());
        BEAST_EXPECT(aliceQueue.size() == (replacedIsBatch ? 3u : 1u));
        BEAST_EXPECT(
            !aliceQueue.empty() && aliceQueue.front().txn->getTransactionID() == replacedId);
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());

        // Drain the queue.
        for (int i = 0; i < 8; ++i)
            env.close();
        BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);

        // Only the queued entry applied: a simple pay of 0.1, or the queued
        // Batch's inners (100 + 1000 = 1100). bob's seq didn't move.
        BEAST_EXPECT(env.balance(dest) == preDest + (replacedIsBatch ? XRP(1100) : XRP(0.1)));
        BEAST_EXPECT(env.seq(bob) == bobSeq);
    }

    void
    testBatchReplacement()
    {
        testcase("batch replacement");

        // An outer Batch can't replace a queued transaction at the same account
        // sequence (see retrieveTxToReplace). A regular tx can't replace a
        // queued Batch either (see testBatch).

        // parameter: replacedIsBatch
        // 1) A Batch can't replace a simple tx.
        testBatchReplacementCase(false);

        // 2) A Batch can't replace a Batch.
        testBatchReplacementCase(true);

        // parameter: throughRegular
        // 3) A Batch filling a sequence gap can't make two Batches wait for
        //    each other.
        testBatchGapCycleCase(false);

        // 4) The same, with the cycle going through a queued regular tx.
        testBatchGapCycleCase(true);
    }

    // Helper for testBatchReplacement. Batch Z (outer dave@daveSeq) has inners
    // at bob@bobSeq and alice@aliceSeq. Batch X (outer carol@carolSeq) has
    // inners at alice@aliceSeq+1 and bob@bobSeq+1, right after Z's. bob then
    // applies a tx at bobSeq directly, which removes Z and leaves a gap at
    // alice@aliceSeq. Batch Y (outer dave@daveSeq) fills the gap with an inner at
    // alice@aliceSeq, so X waits for Y, and has an inner on carol right after
    // X's outer (and after carol's regular tx Q when throughRegular), so Y
    // waits for X. Y is rejected and the queue is unchanged.
    void
    testBatchGapCycleCase(bool throughRegular)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const dave = Account("dave");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), dave);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const baseFee = env.current()->fees().base;
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const carolSeq = env.seq(carol);
        auto const daveSeq = env.seq(dave);

        // Z: removed below to leave the gap at alice@aliceSeq.
        env(batch::outer(dave, daveSeq, batch::calcBatchFee(env, 2, 2), tfAllOrNothing),
            batch::Inner(noop(bob), bobSeq),
            batch::Inner(noop(alice), aliceSeq),
            batch::Sig(bob, alice),
            Ter(terQUEUED));

        // X: its alice inner sits right after Z's.
        env(batch::outer(carol, carolSeq, batch::calcBatchFee(env, 2, 2), tfAllOrNothing),
            batch::Inner(noop(alice), aliceSeq + 1),
            batch::Inner(noop(bob), bobSeq + 1),
            batch::Sig(alice, bob),
            Ter(terQUEUED));

        // Q: carol's regular tx after X.
        std::uint32_t yCarolSeq = carolSeq + 1;
        if (throughRegular)
            env(noop(carol), Seq(yCarolSeq++), Fee(baseFee), Ter(terQUEUED));

        // bob's tx at bobSeq applies directly and consumes the sequence of Z's
        // bob inner, so Z is removed from the queue.
        auto const directFee =
            toDrops(txQ.getMetrics(*env.current()).openLedgerFeeLevel, baseFee) + 1;
        env(noop(bob), Seq(bobSeq), Fee(directFee), Ter(tesSUCCESS));
        BEAST_EXPECT(txQ.getAccountTxs(dave.id()).empty());
        auto const aliceQueue = txQ.getAccountTxs(alice.id());
        BEAST_EXPECT(aliceQueue.size() == 1);
        BEAST_EXPECT(!aliceQueue.empty() && aliceQueue.front().seqProxy.value() == aliceSeq + 1);

        auto const preTxCount = txQ.getMetrics(*env.current()).txCount;
        auto const preCarolQueue = txQ.getAccountTxs(carol.id()).size();

        // Y fills the gap, and its carol inner waits for X (through Q).
        env(batch::outer(dave, daveSeq, batch::calcBatchFee(env, 2, 2), tfAllOrNothing),
            batch::Inner(noop(alice), aliceSeq),
            batch::Inner(noop(carol), yCarolSeq),
            batch::Sig(alice, carol),
            Ter(telCAN_NOT_QUEUE));

        // Y was rolled back; X (and Q) are unchanged.
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == preTxCount);
        BEAST_EXPECT(txQ.getAccountTxs(dave.id()).empty());
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 1);
        BEAST_EXPECT(txQ.getAccountTxs(carol.id()).size() == preCarolQueue);
    }

    // Helper for testBatchQueueEviction. Fills the queue so that the cheapest
    // entry is victim's (a simple tx, or a Batch when victimIsBatch), then
    // submits an incoming tx paying enough to evict it (a regular tx from
    // carol, or a Batch from alice when incomingIsBatch). A Batch never evicts,
    // and is refused with telCAN_NOT_QUEUE_FULL. A regular tx evicts the
    // victim's tx, or, when the victim is a Batch, dave's last tx.
    void
    testBatchQueueEvictionCase(bool victimIsBatch, bool incomingIsBatch)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
                {Keys::kMinimumQueueSize, "6"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const victim = Account("victim");
        auto const dave = Account("dave");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), victim);
        env.close();
        env.fund(XRP(10000), dave);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        // Fill the open ledger so escalation is active and later txs queue.
        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const baseFee = env.current()->fees().base;
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const carolSeq = env.seq(carol);
        auto const victimSeq = env.seq(victim);
        auto const daveSeq = env.seq(dave);

        // The victim is the cheapest byFee_ entry, so it becomes the eviction
        // target. Both variants pay the minimum fee (fee level == kBaseLevel).
        if (victimIsBatch)
        {
            env(batch::outer(victim, victimSeq, batch::calcBatchFee(env, 0, 2), tfAllOrNothing),
                batch::Inner(noop(victim), victimSeq + 1),
                batch::Inner(noop(victim), victimSeq + 2),
                Ter(terQUEUED));
        }
        else
        {
            env(noop(victim), Seq(victimSeq), Fee(baseFee), Ter(terQUEUED));
        }

        // Top the queue up with higher-fee txs from dave (fee level above the
        // victim's) until byFee_ is full. The victim stays the cheapest entry.
        auto const missing = static_cast<std::uint32_t>(
            6 - std::min<std::size_t>(6, txQ.getMetrics(*env.current()).txCount));
        for (std::uint32_t i = 0; i < missing; ++i)
            env(noop(dave), Seq(daveSeq + i), Fee(baseFee * 2), Ter(terQUEUED));
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 6);

        // The incoming tx pays more than the victim, but below the open-ledger
        // fee level.
        bool const evicts = !incomingIsBatch;
        TER const expected = evicts ? TER{terQUEUED} : TER{telCAN_NOT_QUEUE_FULL};
        auto const preDaveQueue = txQ.getAccountTxs(dave.id()).size();
        if (incomingIsBatch)
        {
            env(batch::outer(alice, aliceSeq, batch::calcBatchFee(env, 1, 2) * 8, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 1),
                batch::Inner(noop(bob), bobSeq),
                batch::Sig(bob),
                Ter(expected));
        }
        else
        {
            env(noop(carol), Seq(carolSeq), Fee(baseFee * 100), Ter(expected));
        }

        // The queue is still full. On eviction carol's tx took the slot of the
        // victim, or of dave's last tx when the victim is a Batch (its outer
        // plus two inners stay intact). Otherwise nothing was queued for the
        // incoming tx.
        bool const victimEvicted = evicts && !victimIsBatch;
        bool const daveEvicted = evicts && victimIsBatch;
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 6);
        BEAST_EXPECT(
            txQ.getAccountTxs(victim.id()).size() ==
            (victimEvicted ? 0u : (victimIsBatch ? 3u : 1u)));
        BEAST_EXPECT(
            txQ.getAccountTxs(dave.id()).size() == (daveEvicted ? preDaveQueue - 1 : preDaveQueue));
        BEAST_EXPECT(txQ.getAccountTxs(carol.id()).size() == (evicts ? 1u : 0u));
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty());
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());
    }

    void
    testBatchQueueEviction()
    {
        testcase("batch queue eviction");

        // When the queue is full, a regular tx evicts the last tx of the
        // cheapest account whose last entry is a regular tx (see
        // processQueueIsFull). A Batch never evicts, and is never evicted. An
        // account whose last entry is a Batch inner is skipped too (see
        // testBatch).

        // parameters: victimIsBatch, incomingIsBatch
        // 1) A regular tx evicts a regular tx.
        testBatchQueueEvictionCase(false, false);

        // 2) A Batch can't evict a regular tx.
        testBatchQueueEvictionCase(false, true);

        // 3) A regular tx can't evict a Batch, so it evicts the next cheapest
        //    regular tx.
        testBatchQueueEvictionCase(true, false);

        // 4) A Batch can't evict a Batch.
        testBatchQueueEvictionCase(true, true);
    }

    // Helper for testBatchQueueFullDropPenalty. alice queues a regular tx that
    // expires soon, and ticket-based txs: a Batch with an alice ticket inner
    // and a bob inner, or two regular noops. A raised local fee makes every queued
    // tx fail with a retry result, so nothing leaves the queue. Once alice's
    // regular tx expires (setting her dropPenalty) with the queue nearly full,
    // the failing ticket-based regular tx is dropped, but the Batch is kept.
    void
    testBatchQueueFullDropPenaltyCase(bool isBatch)
    {
        using namespace jtx;

        auto cfg = makeConfig({
            {Keys::kMinimumTxnInLedgerStandalone, "2"},
            {Keys::kLedgersInQueue, "1"},
            {Keys::kMaximumTxnPerAccount, "20"},
            {Keys::kMinimumQueueSize, "10"},
        });
        cfg->localLoadFeeUpdatesEnabled = false;
        Env env(*this, std::move(cfg));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        std::uint32_t const aliceTicket{env.seq(alice) + 1};
        env(ticket::create(alice, 2));
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const baseFee = env.current()->fees().base;
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);

        env(noop(alice),
            Seq(aliceSeq),
            LastLedgerSeq(env.current()->header().seq + 2),
            Ter(terQUEUED));
        if (isBatch)
        {
            env(batch::outer(alice, 0, batch::calcBatchFee(env, 1, 2), tfIndependent),
                batch::Inner(noop(alice), 0, aliceTicket + 1),
                batch::Inner(noop(bob), bobSeq),
                ticket::Use(aliceTicket),
                batch::Sig(bob),
                Ter(terQUEUED));
        }
        else
        {
            env(noop(alice), ticket::Use(aliceTicket), Ter(terQUEUED));
            env(noop(alice), ticket::Use(aliceTicket + 1), Ter(terQUEUED));
        }
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 3);

        // Fill the queue with higher-fee filler txs.
        auto const maybeMaxSize = txQ.getMetrics(*env.current()).txQMaxSize;
        BEAST_EXPECT(maybeMaxSize.has_value());
        if (!maybeMaxSize)
            return;
        std::size_t const maxSize = *maybeMaxSize;
        auto const missing = static_cast<std::uint32_t>(
            maxSize - std::min<std::size_t>(maxSize, txQ.getMetrics(*env.current()).txCount));
        auto const fillerSeq = env.seq(filler);
        for (std::uint32_t i = 0; i < missing; ++i)
            env(noop(filler), Seq(fillerSeq + i), Fee(baseFee * 2), Ter(terQUEUED));
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == maxSize);

        // Every queued tx now fails with telINSUF_FEE_P and stays queued.
        for (int i = 0; i < 30; ++i)
            env.app().getFeeTrack().raiseLocalFee();

        // Close until alice's regular tx has expired.
        for (int i = 0; i < 3; ++i)
            env.close();

        // The expired tx left the queue. Of two regular ticket-based txs, the
        // first one to fail was dropped; the Batch (outer and alice's inner)
        // stays.
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == (isBatch ? 2u : 1u));
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).size() == (isBatch ? 1u : 0u));
        BEAST_EXPECT(env.seq(alice) == aliceSeq);

        while (env.app().getFeeTrack().lowerLocalFee())
            ;
    }

    void
    testBatchQueueFullDropPenalty()
    {
        testcase("batch queue full drop penalty");

        // A ticket-based tx that fails with a retry result while its account
        // has dropPenalty and the queue is nearly full is dropped. A Batch is
        // never evicted, so it stays.
        testBatchQueueFullDropPenaltyCase(false);
        testBatchQueueFullDropPenaltyCase(true);
    }

    void
    testBatchClearQueue()
    {
        testcase("batch clear queue");

        using namespace jtx;

        // 1) A regular tx can't replace a queued Batch, even when it pays enough
        //    to clear the queue. alice queues a regular tx at aliceSeq, then a
        //    Batch at aliceSeq+1 with inners at aliceSeq+2 and aliceSeq+3. A
        //    regular tx at aliceSeq+1 is refused and the queue is unchanged.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);
            auto const baseFee = env.current()->fees().base;

            env(noop(alice), Seq(aliceSeq), Fee(baseFee), Ter(terQUEUED));
            env(batch::outer(alice, aliceSeq + 1, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq + 2),
                batch::Inner(noop(alice), aliceSeq + 3),
                Ter(terQUEUED));
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == 4);

            env(noop(alice),
                Seq(aliceSeq + 1),
                Fee(openLedgerCost(env) * 10),
                Ter(telCAN_NOT_QUEUE));

            // Nothing applied; the queued txs are intact.
            BEAST_EXPECT(env.seq(alice) == aliceSeq);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == 4);
        }

        // 2) A queued Batch is not cleared, even with ticket-based inners.
        //    alice queues a Batch at aliceSeq whose inners use tickets (which
        //    sort after all sequences, so they are outside the range
        //    [Batch, lower_bound(aliceSeq+1))). A regular tx at aliceSeq+1 pays
        //    enough to clear the queue, but clearing would apply the Batch
        //    without checking that its inners are ready, so the tx is queued
        //    behind the Batch instead.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            std::uint32_t const aliceTicket{env.seq(alice) + 1};
            env(ticket::create(alice, 2));
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            auto const batchFee = batch::calcBatchFee(env, 0, 2);

            env(batch::outer(alice, aliceSeq, batchFee, tfAllOrNothing),
                batch::Inner(noop(alice), 0, aliceTicket),
                batch::Inner(noop(alice), 0, aliceTicket + 1),
                Ter(terQUEUED));
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == 3);

            env(noop(alice), Seq(aliceSeq + 1), Fee(openLedgerCost(env) * 10), Ter(terQUEUED));

            // Nothing applied: the Batch (outer + both ticket inners) and the
            // regular tx are queued.
            BEAST_EXPECT(env.seq(alice) == aliceSeq);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).size() == 4);

            // Both apply from the queue.
            for (int i = 0; i < 4; ++i)
                env.close();
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 2);
            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).empty());
            BEAST_EXPECT(env.app().getTxQ().getMetrics(*env.current()).txCount == 0);
        }
    }

    // Helper for testBatchStaleInner. Submits a Batch (outer alice, with the
    // given mode) with two inners: bob pays dest 10 XRP at bobSeq (valid), and
    // alice pays dest 1 XRP at a past sequence, or a past ticket when
    // staleTicket. staleFirst puts the stale inner first. When congested the
    // open ledger is full, so the Batch goes through the queue; otherwise it
    // applies directly. On success only bob's inner applies.
    void
    testBatchStaleInnerCase(
        std::uint32_t mode,
        bool congested,
        bool staleFirst,
        bool staleTicket,
        TER expected)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const filler = Account("filler");
        auto const dest = Account("dest");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();
        env.fund(XRP(10000), dest);
        env.close();

        if (congested)
            fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const preDest = env.balance(dest);
        auto const preTxCount = txQ.getMetrics(*env.current()).txCount;

        auto const staleInner = staleTicket
            ? batch::Inner(pay(alice, dest, XRP(1)), 0, aliceSeq - 1)
            : batch::Inner(pay(alice, dest, XRP(1)), aliceSeq - 1);
        auto const validInner = batch::Inner(pay(bob, dest, XRP(10)), bobSeq);
        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        if (staleFirst)
        {
            env(batch::outer(alice, aliceSeq, batchFee, mode),
                staleInner,
                validInner,
                batch::Sig(bob),
                Ter(expected));
        }
        else
        {
            env(batch::outer(alice, aliceSeq, batchFee, mode),
                validInner,
                staleInner,
                batch::Sig(bob),
                Ter(expected));
        }

        bool const accepted = expected == tesSUCCESS || expected == terQUEUED;
        if (expected == terQUEUED)
        {
            // The stale inner is not queued: alice has only the outer, bob has
            // his inner.
            BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 1);
            BEAST_EXPECT(txQ.getAccountTxs(bob.id()).size() == 1);
        }
        else if (!accepted)
        {
            // The Batch was rejected and the queue is unchanged.
            BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == preTxCount);
            BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty());
            BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());
        }

        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);

        // On success only bob's inner moved value; the stale inner failed on
        // its own.
        BEAST_EXPECT(env.balance(dest) == preDest + (accepted ? XRP(10) : XRP(0)));
        BEAST_EXPECT(env.seq(bob) == bobSeq + (accepted ? 1 : 0));
        BEAST_EXPECT(env.seq(alice) == aliceSeq + (accepted ? 1 : 0));
    }

    void
    testBatchStaleInner()
    {
        testcase("batch stale inner");

        // An inner tx with a past sequence or ticket fails on its own when the
        // Batch applies. Unless the Batch is tfAllOrNothing, that must not
        // reject the whole Batch: it applies directly, or is queued without
        // the stale inner.

        // parameters: mode, congested, staleFirst, staleTicket, expected
        // 1) Applied directly: only tfAllOrNothing is rejected.
        testBatchStaleInnerCase(tfIndependent, false, true, false, tesSUCCESS);
        testBatchStaleInnerCase(tfOnlyOne, false, true, false, tesSUCCESS);
        testBatchStaleInnerCase(tfUntilFailure, false, false, false, tesSUCCESS);
        testBatchStaleInnerCase(tfAllOrNothing, false, false, false, tefPAST_SEQ);

        // 2) Queued: the stale inner is skipped, only tfAllOrNothing is
        //    rejected.
        testBatchStaleInnerCase(tfIndependent, true, true, false, terQUEUED);
        testBatchStaleInnerCase(tfOnlyOne, true, true, false, terQUEUED);
        testBatchStaleInnerCase(tfUntilFailure, true, false, false, terQUEUED);
        testBatchStaleInnerCase(tfAllOrNothing, true, false, false, tefPAST_SEQ);

        // 3) Queued with a past ticket instead of a past sequence.
        testBatchStaleInnerCase(tfIndependent, true, true, true, terQUEUED);

        // 3a) Applied directly with a past ticket. A missing ticket below the
        //     account's Sequence is stale like a past sequence: tfUntilFailure
        //     with it first can't apply an inner, so it is not charged.
        testBatchStaleInnerCase(tfUntilFailure, false, true, true, tefNO_TICKET);
        testBatchStaleInnerCase(tfUntilFailure, false, false, true, tesSUCCESS);
        testBatchStaleInnerCase(tfIndependent, false, true, true, tesSUCCESS);
        testBatchStaleInnerCase(tfAllOrNothing, false, false, true, tefNO_TICKET);

        // 4) tfUntilFailure with the stale inner first can never apply an
        //    inner, so it is rejected both directly and from the queue, with
        //    the stale inner's result.
        testBatchStaleInnerCase(tfUntilFailure, false, true, false, tefPAST_SEQ);
        testBatchStaleInnerCase(tfUntilFailure, true, true, false, tefPAST_SEQ);

        // 5) The stale inner's account has queued txs; the Batch pays the
        //    open-ledger fee.
        testBatchStaleInnerQueuedCase(tfAllOrNothing, tefPAST_SEQ);
        testBatchStaleInnerQueuedCase(tfIndependent, tesSUCCESS);
    }

    // Helper for testBatchStaleInner. carol has a queued tx at carolSeq. alice
    // submits a Batch paying the open-ledger fee with a valid bob inner and a
    // stale carol inner at carolSeq - 1. The stale inner must be detected even
    // though carol has queued txs: a tfAllOrNothing Batch is rejected without
    // being charged, other modes apply the valid inner. carol's queued tx is
    // left intact in both cases.
    void
    testBatchStaleInnerQueuedCase(std::uint32_t mode, TER expected)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const filler = Account("filler");
        auto const dest = Account("dest");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();
        env.fund(XRP(10000), dest);
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const carolSeq = env.seq(carol);

        env(noop(carol), Seq(carolSeq), Ter(terQUEUED));

        auto const preAlice = env.balance(alice);
        auto const preDest = env.balance(dest);
        auto const batchFee = batch::calcBatchFee(env, 2, 2);
        auto const directFee =
            toDrops(txQ.getMetrics(*env.current()).openLedgerFeeLevel, batchFee) + 1;
        env(batch::outer(alice, aliceSeq, directFee, mode),
            batch::Inner(pay(bob, dest, XRP(10)), bobSeq),
            batch::Inner(pay(carol, dest, XRP(1)), carolSeq - 1),
            batch::Sig(bob, carol),
            Ter(expected));

        // The outer pays its fee only if it applied.
        bool const applied = isTesSuccess(expected);
        BEAST_EXPECT(env.seq(alice) == aliceSeq + (applied ? 1 : 0));
        BEAST_EXPECT(env.balance(alice) == preAlice - (applied ? directFee : XRPAmount{0}));
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty());
        BEAST_EXPECT(txQ.getAccountTxs(carol.id()).size() == 1);

        // The inners apply when the ledger closes, and carol's queued tx
        // applies from the queue.
        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);
        BEAST_EXPECT(env.seq(bob) == bobSeq + (applied ? 1 : 0));
        BEAST_EXPECT(env.balance(dest) == preDest + (applied ? XRP(10) : XRP(0)));
        BEAST_EXPECT(env.seq(carol) == carolSeq + 1);
    }

    enum class Collision { Ticket, Seq, BatchInner };

    // Helper for testBatchDirectCollision. bob has a queued entry in a slot
    // (a regular tx on a ticket, a regular tx on bobSeq, or an inner of
    // carol's queued Batch on bobSeq). alice then submits a Batch paying the
    // open-ledger fee whose bob inner uses the same slot. It must not apply
    // directly and consume the slot, and it can't replace the queued entry
    // from the queue either, so it is rejected and the queue is unchanged.
    void
    testBatchDirectCollisionCase(Collision collision)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        std::uint32_t const bobTicket{env.seq(bob) + 1};
        if (collision == Collision::Ticket)
        {
            env(ticket::create(bob, 1));
            env.close();
        }

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const carolSeq = env.seq(carol);

        // Queue the entry that holds bob's slot.
        switch (collision)
        {
            case Collision::Ticket:
                env(noop(bob), ticket::Use(bobTicket), Ter(terQUEUED));
                break;
            case Collision::Seq:
                env(noop(bob), Seq(bobSeq), Ter(terQUEUED));
                break;
            case Collision::BatchInner:
                env(batch::outer(carol, carolSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                    batch::Inner(noop(carol), carolSeq + 1),
                    batch::Inner(noop(bob), bobSeq),
                    batch::Sig(bob),
                    Ter(terQUEUED));
                break;
        }
        auto const preTxCount = txQ.getMetrics(*env.current()).txCount;
        auto const preBobQueue = txQ.getAccountTxs(bob.id()).size();
        auto const preCarolQueue = txQ.getAccountTxs(carol.id()).size();

        // alice's Batch pays the open-ledger fee; its bob inner uses bob's
        // queued slot.
        auto const batchFee = batch::calcBatchFee(env, 1, 2);
        auto const directFee =
            toDrops(txQ.getMetrics(*env.current()).openLedgerFeeLevel, batchFee) + 1;
        auto const bobInner = collision == Collision::Ticket ? batch::Inner(noop(bob), 0, bobTicket)
                                                             : batch::Inner(noop(bob), bobSeq);
        env(batch::outer(alice, aliceSeq, directFee, tfAllOrNothing),
            batch::Inner(noop(alice), aliceSeq + 1),
            bobInner,
            batch::Sig(bob),
            Ter(telCAN_NOT_QUEUE));

        // Nothing applied and the queued entry (and carol's Batch) is intact.
        BEAST_EXPECT(env.seq(alice) == aliceSeq);
        BEAST_EXPECT(env.seq(bob) == bobSeq);
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == preTxCount);
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty());
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).size() == preBobQueue);
        BEAST_EXPECT(txQ.getAccountTxs(carol.id()).size() == preCarolQueue);

        // The queued entry later applies from the queue.
        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);
        if (collision != Collision::Ticket)
            BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
        if (collision == Collision::BatchInner)
            BEAST_EXPECT(env.seq(carol) == carolSeq + 2);
    }

    // Helper for testBatchSharedSlot. alice submits a Batch (mode tfOnlyOne or
    // tfIndependent) with two inners paying dest 1 and 2 XRP that share a
    // sequence, or a ticket when useTicket. When congested the Batch can't be
    // queued, because the queue holds one entry per sequence or ticket.
    // Otherwise it applies directly and only the first alternative pays.
    void
    testBatchSharedSlotCase(std::uint32_t mode, bool useTicket, bool congested)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const dest = Account("dest");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), dest);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        std::uint32_t const aliceTicket{env.seq(alice) + 1};
        if (useTicket)
        {
            env(ticket::create(alice, 1));
            env.close();
        }

        if (congested)
            fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const preDest = env.balance(dest);
        auto const preTxCount = txQ.getMetrics(*env.current()).txCount;

        auto const inner = [&](auto const& amount) {
            return useTicket ? batch::Inner(pay(alice, dest, amount), 0, aliceTicket)
                             : batch::Inner(pay(alice, dest, amount), aliceSeq + 1);
        };
        env(batch::outer(alice, aliceSeq, batch::calcBatchFee(env, 0, 2), mode),
            inner(XRP(1)),
            inner(XRP(2)),
            Ter(congested ? TER{telCAN_NOT_QUEUE} : TER{tesSUCCESS}));

        if (congested)
        {
            // Nothing was queued or applied.
            BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty());
            BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == preTxCount);
            BEAST_EXPECT(env.seq(alice) == aliceSeq);
            return;
        }

        // Only the first alternative applied; the second found its sequence or
        // ticket used.
        env.close();
        BEAST_EXPECT(env.balance(dest) == preDest + XRP(1));
        BEAST_EXPECT(env.seq(alice) == aliceSeq + (useTicket ? 1 : 2));
    }

    void
    testBatchSharedSlot()
    {
        testcase("batch shared slot");

        // Batch::preflight lets tfOnlyOne and tfIndependent inner txs share a
        // sequence or ticket as alternatives. The queue holds one entry per
        // sequence or ticket, so such a Batch can only be applied directly.
        for (auto const mode : {tfOnlyOne, tfIndependent})
        {
            for (bool const useTicket : {false, true})
            {
                testBatchSharedSlotCase(mode, useTicket, false);
                testBatchSharedSlotCase(mode, useTicket, true);
            }
        }
    }

    // Helper for testBatchInnerExpiry. Under congestion, alice queues a Batch
    // with no LastLedgerSequence on the outer, an alice inner, and a bob inner
    // whose LastLedgerSequence is two ledgers ahead. Higher-fee queued txs from
    // carol keep the Batch waiting until bob's inner has expired.
    void
    testBatchInnerExpiryCase(std::uint32_t mode)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "20"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const preAlice = env.balance(alice);
        auto const innerLastValid = env.current()->header().seq + 2;
        auto const batchFee = batch::calcBatchFee(env, 1, 2);

        auto bobInner = batch::Inner(noop(bob), bobSeq);
        bobInner[jss::LastLedgerSequence] = innerLastValid;
        auto const jt = env.jt(
            batch::outer(alice, aliceSeq, batchFee, mode),
            batch::Inner(noop(alice), aliceSeq + 1),
            bobInner,
            batch::Sig(bob));

        // Queue it as a tx from a peer. A tx submitted locally is resubmitted
        // from LocalTxs after it leaves the queue.
        env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal j) {
            auto const result = env.app().getTxQ().apply(env.app(), view, jt.stx, TapNone, j);
            BEAST_EXPECT(result.ter == terQUEUED);
            return result.applied;
        });

        bool const allOrNothing = mode == tfAllOrNothing;
        {
            // For tfAllOrNothing the queue lifetime is the inner's deadline.
            auto const aliceQueue = txQ.getAccountTxs(alice.id());
            if (!BEAST_EXPECT(aliceQueue.size() == 2))
                return;
            BEAST_EXPECT(
                aliceQueue.front().lastValid ==
                (allOrNothing ? std::optional<LedgerIndex>(innerLastValid) : std::nullopt));
        }

        // Keep the Batch waiting until the ledger at bob's inner's deadline
        // has closed: fill each open ledger, and queue more carol txs at a
        // higher fee level than the Batch than the next ledger expects (at
        // most the number of txs in the ledger being closed).
        auto const baseFee = env.current()->fees().base;
        auto carolSeq = env.seq(carol);
        while (env.closed()->header().seq < innerLastValid)
        {
            fillQueue(env, filler);
            auto const count = txQ.getMetrics(*env.current()).txInLedger + 1;
            for (std::size_t i = 0; i < count; ++i)
                env(noop(carol), Seq(carolSeq++), Fee(baseFee * 2), Ter(terQUEUED));
            env.close();
            BEAST_EXPECT(env.seq(alice) == aliceSeq);
        }

        // A tfAllOrNothing Batch expired with bob's inner and was removed from
        // every account. Another mode stays queued.
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).empty() == allOrNothing);
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty() == allOrNothing);

        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);
        // bob's inner expired either way.
        BEAST_EXPECT(env.seq(bob) == bobSeq);
        if (allOrNothing)
        {
            // Alice was never charged.
            BEAST_EXPECT(env.seq(alice) == aliceSeq);
            BEAST_EXPECT(env.balance(alice) == preAlice);
        }
        else
        {
            // The outer and alice's inner applied.
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 2);
            BEAST_EXPECT(env.balance(alice) == preAlice - batchFee);
        }
    }

    void
    testBatchInnerExpiry()
    {
        testcase("batch inner expiry");

        // Inner txs are not in byFee_, so only the outer's lastValid is checked
        // for expiry. For tfAllOrNothing it is the earliest deadline of the
        // outer and inner txs: an expired inner fails the whole Batch after
        // the outer fee is charged.
        // 1) tfAllOrNothing expires with its inner.
        testBatchInnerExpiryCase(tfAllOrNothing);

        // 2) tfIndependent keeps the outer's deadline, and its other inner
        //    still applies.
        testBatchInnerExpiryCase(tfIndependent);
    }

    // Helper for testBatchInnerConsumed. Under congestion, alice queues a
    // Batch with a bob inner and a carol inner (bob's first when bobFirst).
    // bob then directly applies his own tx on the inner's sequence. When kept,
    // the Batch stays queued without bob's inner, and carol's inner applies
    // later. Otherwise the whole Batch is removed.
    void
    testBatchInnerConsumedCase(std::uint32_t mode, bool bobFirst, bool kept)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        auto const carolSeq = env.seq(carol);
        auto const preAlice = env.balance(alice);
        auto const batchFee = batch::calcBatchFee(env, 2, 2);

        auto const bobInner = batch::Inner(noop(bob), bobSeq);
        auto const carolInner = batch::Inner(noop(carol), carolSeq);
        if (bobFirst)
        {
            env(batch::outer(alice, aliceSeq, batchFee, mode),
                bobInner,
                carolInner,
                batch::Sig(bob, carol),
                Ter(terQUEUED));
        }
        else
        {
            env(batch::outer(alice, aliceSeq, batchFee, mode),
                carolInner,
                bobInner,
                batch::Sig(bob, carol),
                Ter(terQUEUED));
        }
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).size() == 1);
        BEAST_EXPECT(txQ.getAccountTxs(carol.id()).size() == 1);

        // bob's own tx pays the open-ledger fee and uses bobSeq.
        env(noop(bob), Seq(bobSeq), Fee(openLedgerCost(env)), Ter(tesSUCCESS));

        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == (kept ? 1u : 0u));
        BEAST_EXPECT(txQ.getAccountTxs(carol.id()).size() == (kept ? 1u : 0u));

        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);
        BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
        BEAST_EXPECT(env.seq(carol) == carolSeq + (kept ? 1 : 0));
        BEAST_EXPECT(env.seq(alice) == aliceSeq + (kept ? 1 : 0));
        BEAST_EXPECT(env.balance(alice) == preAlice - (kept ? batchFee : XRPAmount{0}));
    }

    void
    testBatchInnerConsumed()
    {
        testcase("batch inner consumed");

        // A directly-applied tx that uses a queued inner's sequence makes that
        // inner unusable. As at admission, only a tfAllOrNothing Batch is
        // removed outright; other modes keep their remaining inners.
        // parameters: mode, bobFirst, kept
        testBatchInnerConsumedCase(tfAllOrNothing, true, false);
        testBatchInnerConsumedCase(tfIndependent, true, true);
        testBatchInnerConsumedCase(tfOnlyOne, true, true);

        // tfUntilFailure stops at bob's inner, so carol's inner after it can't
        // apply, and nothing is left.
        testBatchInnerConsumedCase(tfUntilFailure, true, false);

        // With carol's inner first, tfUntilFailure still applies it.
        testBatchInnerConsumedCase(tfUntilFailure, false, true);
    }

    void
    testBatchDirectCollision()
    {
        testcase("batch direct collision");

        // A Batch paying the open-ledger fee must not directly apply an inner
        // tx into a ticket or sequence held by a queued entry.
        // 1) Queued regular tx on the same ticket.
        testBatchDirectCollisionCase(Collision::Ticket);

        // 2) Queued regular tx on the same sequence.
        testBatchDirectCollisionCase(Collision::Seq);

        // 3) Queued inner tx of another Batch on the same sequence.
        testBatchDirectCollisionCase(Collision::BatchInner);

        // 4) The outer's own sequence is held by an inner of another queued
        //    Batch Z. Like a regular tx, the Batch applies directly, and Z can
        //    no longer apply, so it is removed from every account.
        {
            using namespace jtx;

            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const carol = Account("carol");
            auto const dave = Account("dave");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), bob);
            env.close();
            env.fund(XRP(10000), carol);
            env.close();
            env.fund(XRP(10000), dave);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const& txQ = env.app().getTxQ();
            auto const aliceSeq = env.seq(alice);
            auto const bobSeq = env.seq(bob);
            auto const carolSeq = env.seq(carol);
            auto const daveSeq = env.seq(dave);

            // Z: outer carol, inners carol@carolSeq+1 and bob@bobSeq.
            env(batch::outer(carol, carolSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                batch::Inner(noop(carol), carolSeq + 1),
                batch::Inner(noop(bob), bobSeq),
                batch::Sig(bob),
                Ter(terQUEUED));
            auto const preTxCount = txQ.getMetrics(*env.current()).txCount;

            // bob's Batch at bobSeq pays the open-ledger fee. Its inners are on
            // accounts with no queued txs, so only its outer slot collides.
            auto const batchFee = batch::calcBatchFee(env, 2, 2);
            auto const directFee =
                toDrops(txQ.getMetrics(*env.current()).openLedgerFeeLevel, batchFee) + 1;
            env(batch::outer(bob, bobSeq, directFee, tfAllOrNothing),
                batch::Inner(noop(alice), aliceSeq),
                batch::Inner(noop(dave), daveSeq),
                batch::Sig(alice, dave),
                Ter(tesSUCCESS));

            // Z (outer and both inners) was removed.
            BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == preTxCount - 1);
            BEAST_EXPECT(txQ.getAccountTxs(carol.id()).empty());
            BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());

            // bob's Batch and its inners applied; Z never ran.
            for (int i = 0; i < 4; ++i)
                env.close();
            BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
            BEAST_EXPECT(env.seq(alice) == aliceSeq + 1);
            BEAST_EXPECT(env.seq(dave) == daveSeq + 1);
            BEAST_EXPECT(env.seq(carol) == carolSeq);
        }
    }

    // Helper for testBatchInnerCreates. Under congestion alice queues a Batch
    // whose first inner is a TicketCreate at aliceSeq+1 (creating ticket
    // aliceSeq+2) and whose second inner uses ticketSeq. A ticket created by the
    // earlier inner is accepted although it is not in the ledger yet.
    void
    testBatchInnerTicketCase(std::uint32_t mode, std::uint32_t ticketOffset, TER expected)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        std::uint32_t const ticketSeq = aliceSeq + ticketOffset;

        env(batch::outer(alice, aliceSeq, batch::calcBatchFee(env, 0, 2), mode),
            batch::Inner(ticket::create(alice, 1), aliceSeq + 1),
            batch::Inner(noop(alice), 0, ticketSeq),
            Ter(expected));

        bool const queued = expected == terQUEUED;
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == (queued ? 3u : 0u));
        BEAST_EXPECT(env.seq(alice) == aliceSeq);
        if (!queued)
            return;

        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);

        // The outer, the TicketCreate (Sequence plus one ticket) and the
        // ticket inner applied: the ticket was created and consumed.
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
        BEAST_EXPECT(!env.le(keylet::ticket(alice.id(), SeqProxy::rawTicket(ticketSeq))));
    }

    // Helper for testBatchInnerCreates. alice has a ticket aliceTicket in the
    // ledger. A Batch (outer alice@aliceSeq, or bob when !outerIsAlice) has a
    // TicketCreate inner that uses aliceTicket and creates one ticket at
    // alice's current Sequence, and an inner that uses that ticket. With
    // alice's outer, alice's Sequence is aliceSeq+1 when the TicketCreate runs,
    // so the created ticket is aliceSeq+1; otherwise it is aliceSeq. When
    // congested the Batch goes through the queue; otherwise it applies
    // directly.
    void
    testBatchInnerTicketBasedCreateCase(bool outerIsAlice, bool congested, TER expected)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        std::uint32_t const aliceTicket{env.seq(alice) + 1};
        env(ticket::create(alice, 1));
        env.close();

        if (congested)
            fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const aliceSeq = env.seq(alice);
        auto const bobSeq = env.seq(bob);
        std::uint32_t const createdTicket = outerIsAlice ? aliceSeq + 1 : aliceSeq;

        auto const createInner = batch::Inner(ticket::create(alice, 1), 0, aliceTicket);
        auto const useInner = batch::Inner(noop(alice), 0, createdTicket);
        if (outerIsAlice)
        {
            env(batch::outer(alice, aliceSeq, batch::calcBatchFee(env, 0, 2), tfAllOrNothing),
                createInner,
                useInner,
                Ter(expected));
        }
        else
        {
            env(batch::outer(bob, bobSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                createInner,
                useInner,
                batch::Sig(alice),
                Ter(expected));
        }

        bool const queued = expected == terQUEUED;
        bool const applied = queued || isTesSuccess(expected);
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == (queued ? 3u : 0u));
        if (!applied)
        {
            BEAST_EXPECT(env.seq(alice) == aliceSeq);
            return;
        }

        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);

        // alice's outer, if any, and the TicketCreate (one ticket) advanced
        // alice's Sequence, and both tickets were consumed.
        BEAST_EXPECT(env.seq(alice) == aliceSeq + (outerIsAlice ? 2 : 1));
        BEAST_EXPECT(!env.le(keylet::ticket(alice.id(), SeqProxy::rawTicket(aliceTicket))));
        BEAST_EXPECT(!env.le(keylet::ticket(alice.id(), SeqProxy::rawTicket(createdTicket))));
    }

    void
    testBatchInnerCreates()
    {
        testcase("batch inner creates");

        using namespace jtx;

        // An inner tx may use a ticket created by an earlier inner tx of the
        // same Batch, as when the Batch is applied directly.
        // parameters: mode, ticketOffset, expected
        // 1) The ticket is created by the earlier TicketCreate inner.
        testBatchInnerTicketCase(tfAllOrNothing, 2, terQUEUED);
        testBatchInnerTicketCase(tfIndependent, 2, terQUEUED);

        // 2) The ticket is outside the range the TicketCreate inner creates.
        testBatchInnerTicketCase(tfAllOrNothing, 3, terPRE_TICKET);

        // parameters: outerIsAlice, congested, expected
        // 4) A ticket-based TicketCreate inner after alice's sequence-based
        //    outer: its tickets start at the known Sequence.
        testBatchInnerTicketBasedCreateCase(true, true, terQUEUED);

        // 5) No sequence-based tx of alice runs earlier in the Batch, so the
        //    starting Sequence isn't known and the Batch can't be queued,
        //    although it is valid: applied directly, it creates and uses the
        //    ticket.
        testBatchInnerTicketBasedCreateCase(false, true, terPRE_TICKET);
        testBatchInnerTicketBasedCreateCase(false, false, tesSUCCESS);

        // 3) An inner tx from an account that an earlier inner tx creates is
        //    not queued: a new account gets the Sequence of the ledger it is
        //    created in, which a queued Batch can't match.
        {
            Env env(
                *this,
                makeConfig({
                    {Keys::kMinimumTxnInLedgerStandalone, "2"},
                    {Keys::kLedgersInQueue, "3"},
                    {Keys::kMaximumTxnPerAccount, "10"},
                }));

            auto const alice = Account("alice");
            auto const carol = Account("carol");
            auto const filler = Account("filler");

            env.fund(XRP(10000), alice);
            env.close();
            env.fund(XRP(10000), filler);
            env.close();

            fillQueue(env, filler);

            auto const aliceSeq = env.seq(alice);
            env(batch::outer(alice, aliceSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                batch::Inner(pay(alice, carol, XRP(1000)), aliceSeq + 1),
                batch::Inner(noop(carol), env.current()->seq()),
                batch::Sig(carol),
                Ter(terNO_ACCOUNT));

            BEAST_EXPECT(env.app().getTxQ().getAccountTxs(alice.id()).empty());
            BEAST_EXPECT(!env.le(keylet::account(carol.id())));
        }
    }

    enum class BlockerCase { RegularKey, SignerList, ForeignBefore, ReplaceOuter };

    // Helper for testBatchBlocker. Under congestion alice queues a Batch
    // (outer alice@aliceSeq) with a blocker inner on alice (SetRegularKey, or
    // SignerListSet) and a noop bob inner. A Batch and its inner txs are one
    // queue unit, so the blocker may share alice's queue with its own Batch,
    // but not with other transactions.
    void
    testBatchBlockerCase(BlockerCase blockerCase)
    {
        using namespace jtx;

        Env env(
            *this,
            makeConfig({
                {Keys::kMinimumTxnInLedgerStandalone, "2"},
                {Keys::kLedgersInQueue, "3"},
                {Keys::kMaximumTxnPerAccount, "10"},
            }));

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const filler = Account("filler");

        env.fund(XRP(10000), alice);
        env.close();
        env.fund(XRP(10000), bob);
        env.close();
        env.fund(XRP(10000), carol);
        env.close();
        env.fund(XRP(10000), filler);
        env.close();

        fillQueue(env, filler);

        auto const& txQ = env.app().getTxQ();
        auto const baseFee = env.current()->fees().base;
        auto const bobSeq = env.seq(bob);

        // ForeignBefore: alice's regular tx is queued in front of the Batch.
        std::uint32_t const aliceSeq = env.seq(alice);
        std::uint32_t const outerSeq =
            blockerCase == BlockerCase::ForeignBefore ? aliceSeq + 1 : aliceSeq;
        if (blockerCase == BlockerCase::ForeignBefore)
            env(noop(alice), Seq(aliceSeq), Ter(terQUEUED));

        auto const blockerInner = blockerCase == BlockerCase::SignerList
            ? batch::Inner(signers(alice, 1, {{carol, 1}}), outerSeq + 1)
            : batch::Inner(regkey(alice, carol), outerSeq + 1);

        // The blocker can't share alice's queue with a foreign tx.
        if (blockerCase == BlockerCase::ForeignBefore)
        {
            env(batch::outer(alice, outerSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
                blockerInner,
                batch::Inner(noop(bob), bobSeq),
                batch::Sig(bob),
                Ter(telCAN_NOT_QUEUE_BLOCKS));
            BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 1);
            BEAST_EXPECT(txQ.getAccountTxs(bob.id()).empty());
            return;
        }

        // The blocker shares alice's queue with its own outer.
        env(batch::outer(alice, outerSeq, batch::calcBatchFee(env, 1, 2), tfAllOrNothing),
            blockerInner,
            batch::Inner(noop(bob), bobSeq),
            batch::Sig(bob),
            Ter(terQUEUED));
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 2);
        BEAST_EXPECT(txQ.getAccountTxs(bob.id()).size() == 1);

        if (blockerCase == BlockerCase::ReplaceOuter)
        {
            // A regular tx can't replace the outer of a queued Batch, so the
            // Batch, including the blocker, stays queued.
            env(noop(alice), Seq(aliceSeq), Fee(baseFee * 2), Ter(telCAN_NOT_QUEUE));
            BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 2);
            BEAST_EXPECT(txQ.getAccountTxs(bob.id()).size() == 1);
            return;
        }

        // A foreign tx can't be queued behind the blocker.
        env(noop(alice), Seq(aliceSeq + 2), Ter(telCAN_NOT_QUEUE_BLOCKED));
        BEAST_EXPECT(txQ.getAccountTxs(alice.id()).size() == 2);

        for (int i = 0; i < 4; ++i)
            env.close();
        BEAST_EXPECT(txQ.getMetrics(*env.current()).txCount == 0);
        // The outer and the blocker inner applied. The blocked tx is resubmitted
        // locally and applies once the blocker is in the ledger.
        BEAST_EXPECT(env.seq(alice) == aliceSeq + 3);
        BEAST_EXPECT(env.seq(bob) == bobSeq + 1);
        if (blockerCase == BlockerCase::RegularKey)
        {
            BEAST_EXPECT(env.le(alice)->getAccountID(sfRegularKey) == carol.id());
        }
        else
        {
            BEAST_EXPECT(env.le(keylet::signerList(alice.id())));
        }
    }

    void
    testBatchBlocker()
    {
        testcase("batch blocker");

        // 1) A SetRegularKey inner is queued with its own outer, and blocks
        //    alice's later txs.
        testBatchBlockerCase(BlockerCase::RegularKey);

        // 2) The same with a SignerListSet inner.
        testBatchBlockerCase(BlockerCase::SignerList);

        // 3) A blocker inner can't join alice's queue with a foreign tx.
        testBatchBlockerCase(BlockerCase::ForeignBefore);

        // 4) Replacing the outer removes the Batch with its blocker.
        testBatchBlockerCase(BlockerCase::ReplaceOuter);
    }

    void
    run() override
    {
        testQueueSeq();
        testQueueTicket();
        testTecResult();
        testLocalTxRetry();
        testLastLedgerSeq();
        testZeroFeeTxn();
        testFailInPreclaim();
        testQueuedTxFails();
        testMultiTxnPerAccount();
        testTieBreaking();
        testAcctTxnID();
        testMaximum();
        testUnexpectedBalanceChange();
        testBlockersSeq();
        testBlockersTicket();
        testInFlightBalance();
        testSponsorTxCannotQueue();
        testDelegateTxCannotQueue();
        testConsequences();
        testBatch();
        testBatchAcceptOrder();
        testBatchReplacement();
        testBatchQueueEviction();
        testBatchQueueFullDropPenalty();
        testBatchClearQueue();
        testBatchStaleInner();
        testBatchSharedSlot();
        testBatchInnerExpiry();
        testBatchInnerConsumed();
        testBatchDirectCollision();
        testBatchInnerCreates();
        testBatchBlocker();
    }

    void
    runMetaInfo()
    {
        testAcctInQueueButEmpty();
        testRPC();
        testExpirationReplacement();
        testFullQueueGapFill();
        testSignAndSubmitSequence();
        testAccountInfo();
        testServerInfo();
        testServerSubscribe();
        testClearQueuedAccountTxs();
        testScaling();
        testInLedgerSeq();
        testInLedgerTicket();
        testReExecutePreflight();
        testQueueFullDropPenalty();
        testCancelQueuedOffers();
        testZeroReferenceFee();
    }
};

class TxQMetaInfo_test : public TxQPosNegFlows_test
{
    void
    run() override
    {
        runMetaInfo();
    }
};

BEAST_DEFINE_TESTSUITE_PRIO(TxQPosNegFlows, app, xrpl, 1);
BEAST_DEFINE_TESTSUITE_PRIO(TxQMetaInfo, app, xrpl, 1);

}  // namespace xrpl::test
