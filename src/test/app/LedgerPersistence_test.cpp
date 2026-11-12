#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerPersistence.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/JobTypes.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/PendingSaves.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/rdb/RelationalDatabase.h>
#include <xrpl/shamap/Family.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <latch>
#include <memory>
#include <thread>
#include <utility>

namespace xrpl::test {

class LedgerPersistence_test : public beast::unit_test::Suite
{
    /**
     * @brief Close a ledger and wait until nothing else is saving it.
     *
     * Publication saves the ledger again on a job thread. Waiting for it keeps
     * the saves a test makes from interleaving with that write.
     *
     * @param env The environment to close a ledger in.
     * @return The closed ledger.
     */
    std::shared_ptr<Ledger const>
    closeAndSettle(jtx::Env& env)
    {
        env.close();
        auto& lm = env.app().getLedgerMaster();
        auto const ledger = lm.getClosedLedger();

        env.app().getJobQueue().rendezvous();
        auto const published = lm.getPublishedLedger();
        BEAST_EXPECT(published && published->header().seq >= ledger->header().seq);
        return ledger;
    }

    void
    testSynchronousSaveWritesWhenFlagged()
    {
        testcase("synchronous save writes when flagged");
        using namespace jtx;

        Env env(*this);
        auto const ledger = closeAndSettle(env);
        auto const seq = ledger->header().seq;
        auto& db = env.app().getRelationalDatabase();

        // The first save writes the row and sets the SAVED flag.
        BEAST_EXPECT(pendSaveValidated(env.app(), ledger, true, false));
        BEAST_EXPECT(db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(any(
            env.app().getHashRouter().getFlags(ledger->header().hash) & HashRouterFlags::SAVED));

        // The state a failed save leaves behind between its two cleanup steps.
        db.deleteBeforeLedgerSeq(seq + 1);
        BEAST_EXPECT(!db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(!env.app().getPendingSaves().pending(seq));

        // A synchronous retry writes the row again.
        BEAST_EXPECT(pendSaveValidated(env.app(), ledger, true, false));
        BEAST_EXPECT(db.getLedgerInfoByIndex(seq).has_value());
    }

    void
    testSynchronousSaveWaitsForSaveInProgress()
    {
        testcase("synchronous save waits for a save in progress");
        using namespace jtx;

        Env env(*this);
        auto const ledger = closeAndSettle(env);
        auto const seq = ledger->header().seq;
        auto& db = env.app().getRelationalDatabase();
        auto& saves = env.app().getPendingSaves();

        // Another thread is saving this ledger and has deleted its row so far.
        BEAST_EXPECT(saves.shouldWork(seq));
        BEAST_EXPECT(saves.startWork(seq));
        db.deleteBeforeLedgerSeq(seq + 1);

        // That the claim waits is checked by the gtest suite of PendingSaves, where no database
        // write sits between the claim and the check. Here the end result is checked: once the save
        // in progress has released the sequence without a row, the synchronous save writes it.
        std::latch started{1};
        std::thread saver([&] {
            started.count_down();
            pendSaveValidated(env.app(), ledger, true, false);
        });

        started.wait();
        saves.finishWork(seq);
        saver.join();
        BEAST_EXPECT(db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(!saves.pending(seq));
    }

    void
    testAsynchronousSaveRunsOnJobQueue()
    {
        testcase("asynchronous save runs on the job queue");
        using namespace jtx;

        Env env(*this);
        auto const ledger = closeAndSettle(env);
        auto const seq = ledger->header().seq;
        auto& db = env.app().getRelationalDatabase();
        auto& saves = env.app().getPendingSaves();

        // The close saved the ledger, so the flag is cleared to let the request schedule a save.
        BEAST_EXPECT(
            env.app().getHashRouter().clearFlags(ledger->header().hash, HashRouterFlags::SAVED));
        db.deleteBeforeLedgerSeq(seq + 1);
        BEAST_EXPECT(!db.getLedgerInfoByIndex(seq).has_value());

        // The request returns at once, and the job writes the row.
        BEAST_EXPECT(pendSaveValidated(env.app(), ledger, false, false));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(!saves.pending(seq));

        // A repeat is deduplicated by the flag, so nothing is scheduled.
        db.deleteBeforeLedgerSeq(seq + 1);
        BEAST_EXPECT(pendSaveValidated(env.app(), ledger, false, false));
        BEAST_EXPECT(!saves.pending(seq));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(!db.getLedgerInfoByIndex(seq).has_value());
    }

    void
    testQueuedSaveAbortsWhenWriteWasTaken()
    {
        testcase("queued save aborts when the write was taken");
        using namespace jtx;

        // Jobs that wait on a latch hold every slot of the job type, so the save job stays queued
        // while a synchronous caller claims and performs the write.
        auto const slots = JobTypes::instance().get(JtPuboldledger).limit();

        // Standalone mode runs one job thread. The held jobs occupy one thread each, and the spare
        // threads keep the rest of the queue running.
        static constexpr auto kSpareWorkers = 2;
        Env env(*this, envconfig([slots](std::unique_ptr<Config> cfg) {
            cfg->forceMultiThread = true;
            cfg->workers = slots + kSpareWorkers;
            return cfg;
        }));
        auto const ledger = closeAndSettle(env);
        auto const seq = ledger->header().seq;
        auto& db = env.app().getRelationalDatabase();
        auto& jobs = env.app().getJobQueue();
        auto& saves = env.app().getPendingSaves();

        std::latch holding{slots};
        std::latch release{1};
        for (int i = 0; i < slots; ++i)
        {
            BEAST_EXPECT(jobs.addJob(JtPuboldledger, "hold", [&] {
                holding.count_down();
                release.wait();
            }));
        }
        // Every slot is taken once every job has started.
        holding.wait();

        BEAST_EXPECT(
            env.app().getHashRouter().clearFlags(ledger->header().hash, HashRouterFlags::SAVED));
        db.deleteBeforeLedgerSeq(seq + 1);

        // The save job is queued behind the held slots.
        BEAST_EXPECT(pendSaveValidated(env.app(), ledger, false, false));
        BEAST_EXPECT(saves.pending(seq));
        BEAST_EXPECT(!db.getLedgerInfoByIndex(seq).has_value());

        // A synchronous caller takes the scheduled work and writes.
        BEAST_EXPECT(pendSaveValidated(env.app(), ledger, true, false));
        BEAST_EXPECT(db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(!saves.pending(seq));

        // The job now runs, finds the work gone, and leaves the row alone.
        release.count_down();
        jobs.rendezvous();
        BEAST_EXPECT(db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(!saves.pending(seq));
    }

    /**
     * @brief Build a ledger whose transaction map cannot be read below its root.
     *
     * The next ledger is built in memory with the closed ledger's transactions,
     * and only the root node of its transaction map is written to the node
     * store. A ledger loaded from the header then reads a hole under that
     * root, which is the state a save finds when the accepted ledger is
     * missing nodes.
     *
     * @param env The environment whose closed ledger and node store are used.
     * @param closed The closed ledger to build on.
     * @return The loaded ledger with the hole.
     */
    std::shared_ptr<Ledger const>
    ledgerMissingTransactionNodes(jtx::Env& env, std::shared_ptr<Ledger const> const& closed)
    {
        // The keys are altered, since a leaf equal to one of the closed ledger's would already
        // be in the node store.
        auto const next = std::make_shared<Ledger>(*closed, env.timeKeeper().closeTime());
        for (auto const& [tx, meta] : closed->txs)
        {
            auto key = tx->getTransactionID();
            *key.begin() ^= 0xFF;
            next->rawTxInsert(
                key,
                std::make_shared<Serializer const>(tx->getSerializer()),
                std::make_shared<Serializer const>(meta->getSerializer()));
        }
        BEAST_EXPECT(next->setImmutable());

        // visitNodes reports the root first. Stop after it, so every node below stays absent.
        auto& family = env.app().getNodeFamily();
        bool stored = false;
        next->txMap().visitNodes([&](SHAMapTreeNode& node) {
            if (stored)
                return false;
            Serializer s;
            node.serializeWithPrefix(s);
            family.db().store(
                NodeObjectType::TransactionNode,
                std::move(s.modData()),
                node.getHash().asUInt256(),
                next->header().seq);
            stored = true;
            return true;
        });

        auto const ledger =
            loadLedgerHelper(next->header(), closed->rules(), closed->fees(), env.app(), false);
        BEAST_EXPECT(ledger && ledger->isImmutable());
        return ledger;
    }

    void
    testFailedSaveReleasesTheLedger()
    {
        testcase("save that reports failure releases the ledger");
        using namespace jtx;

        Env env(*this);
        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        auto const closed = closeAndSettle(env);
        BEAST_EXPECT(closed->txs.begin() != closed->txs.end());

        // The backend returns false, without throwing, when the accepted ledger is missing nodes.
        auto const ledger = ledgerMissingTransactionNodes(env, closed);
        if (!BEAST_EXPECT(ledger))
            return;
        auto const seq = ledger->header().seq;
        auto& db = env.app().getRelationalDatabase();
        auto& lm = env.app().getLedgerMaster();
        auto& router = env.app().getHashRouter();

        // The synchronous save reports failure, and the flag it set is gone again.
        BEAST_EXPECT(!pendSaveValidated(env.app(), ledger, true, false));
        BEAST_EXPECT(!db.getLedgerInfoByIndex(seq).has_value());
        BEAST_EXPECT(!any(router.getFlags(ledger->header().hash) & HashRouterFlags::SAVED));
        BEAST_EXPECT(!env.app().getPendingSaves().pending(seq));

        // Accepting the ledger does not advertise a sequence the database does not hold.
        lm.setFullLedger(ledger, true, false);
        BEAST_EXPECT(!lm.haveLedger(seq));
        BEAST_EXPECT(!any(router.getFlags(ledger->header().hash) & HashRouterFlags::SAVED));

        // Nor does an asynchronous acceptance, whose save fails on a job thread. The range is
        // registered before the job is queued, so the job's removal cannot be undone by it.
        lm.setFullLedger(ledger, false, false);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(!lm.haveLedger(seq));
        BEAST_EXPECT(!any(router.getFlags(ledger->header().hash) & HashRouterFlags::SAVED));
        BEAST_EXPECT(!env.app().getPendingSaves().pending(seq));
    }

    void
    run() override
    {
        testSynchronousSaveWritesWhenFlagged();
        testSynchronousSaveWaitsForSaveInProgress();
        testAsynchronousSaveRunsOnJobQueue();
        testQueuedSaveAbortsWhenWriteWasTaken();
        testFailedSaveReleasesTheLedger();
    }
};

BEAST_DEFINE_TESTSUITE(LedgerPersistence, app, xrpl);

}  // namespace xrpl::test
