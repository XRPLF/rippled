#include <xrpl/nodestore/Database.h>

#include <tests/libxrpl/helpers/TestSink.h>
#include <tests/libxrpl/helpers/ThrowingNodeStore.h>
#include <tests/libxrpl/nodestore/TestBase.h>

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/scope.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/xor_shift_engine.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/nodestore/Backend.h>
#include <xrpl/nodestore/DummyScheduler.h>
#include <xrpl/nodestore/Manager.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/nodestore/Types.h>
#include <xrpl/nodestore/detail/DatabaseRotatingImp.h>
#include <xrpl/protocol/SystemParameters.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace xrpl::node_store {

namespace {

std::vector<std::string>
allBackends()
{
#if XRPL_ROCKSDB_AVAILABLE
    return {"memory", "nudb", "rocksdb"};
#else
    return {"memory", "nudb"};
#endif
}

std::vector<std::string>
persistentBackends()
{
    std::vector<std::string> types{"nudb"};
#if XRPL_ROCKSDB_AVAILABLE
    types.emplace_back("rocksdb");
#endif
    return types;
}

std::vector<std::string>
importBackends()
{
    std::vector<std::string> types{"nudb"};
#if XRPL_ROCKSDB_AVAILABLE
    types.emplace_back("rocksdb");
#endif
#ifdef XRPL_ENABLE_SQLITE_BACKEND_TESTS
    types.emplace_back("sqlite");
#endif
    return types;
}

}  // namespace

// Shared setup for the parameterized Database tests: builds the node params,
// journal and a predictable batch per test, mirroring Backend.cpp's fixture.
struct NodeStoreDatabaseTestBase : public ::testing::TestWithParam<std::string>
{
public:
    NodeStoreDatabaseTestBase()
    {
        nodeParams.set("type", GetParam());
        nodeParams.set("path", nodeDb.path());

        beast::XorShiftEngine rng(kSeedValue);
        batch = createPredictableBatch(kNumObjects, rng());
    }

    std::unique_ptr<Database>
    makeDatabase()
    {
        return Manager::instance().makeDatabase(megabytes(4), scheduler, 2, nodeParams, journal);
    }

    DummyScheduler scheduler;
    TempDir const nodeDb;
    beast::Journal const journal{TestSink::instance()};
    Section nodeParams;
    Batch batch;
};

struct NodeStoreDatabaseTest : public NodeStoreDatabaseTestBase
{
};

struct NodeStoreDatabasePersistenceTest : public NodeStoreDatabaseTestBase
{
};

TEST_P(NodeStoreDatabaseTest, store_and_fetch)
{
    auto db = makeDatabase();

    storeBatch(*db, batch);

    {
        SCOPED_TRACE("read in original order");
        auto const copy = fetchCopyOfBatch(*db, batch);
        EXPECT_EQ(batch, copy);
    }

    {
        SCOPED_TRACE("read in shuffled order");
        beast::XorShiftEngine rng(kSeedValue);
        std::shuffle(batch.begin(), batch.end(), rng);
        auto const copy = fetchCopyOfBatch(*db, batch);
        EXPECT_EQ(batch, copy);
    }
}

TEST_P(NodeStoreDatabasePersistenceTest, round_trip)
{
    {
        auto db = makeDatabase();
        storeBatch(*db, batch);
    }

    // re-open without the ephemeral db
    auto db = makeDatabase();

    auto copy = fetchCopyOfBatch(*db, batch);
    std::ranges::sort(batch, LessThan{});
    std::ranges::sort(copy, LessThan{});
    EXPECT_EQ(batch, copy);
}

// missing-key path at the Database layer. Mirrors Backend's fetch_missing —
// fetching keys that were never stored must return nullptr (NotFound).
TEST_P(NodeStoreDatabaseTest, fetch_missing)
{
    auto db = makeDatabase();

    // never store: every key must be absent
    fetchMissing(*db, batch);
}

INSTANTIATE_TEST_SUITE_P(
    NodeStoreBackends,
    NodeStoreDatabaseTest,
    ::testing::ValuesIn(allBackends()),
    [](::testing::TestParamInfo<std::string> const& info) { return info.param; });

INSTANTIATE_TEST_SUITE_P(
    PersistentBackends,
    NodeStoreDatabasePersistenceTest,
    ::testing::ValuesIn(persistentBackends()),
    [](::testing::TestParamInfo<std::string> const& info) { return info.param; });

TEST(NodeStoreDatabase, memory_earliest_seq)
{
    DummyScheduler scheduler;
    TempDir const nodeDb;
    Section nodeParams;
    nodeParams.set("type", "memory");
    nodeParams.set("path", nodeDb.path());

    beast::Journal const journal(TestSink::instance());

    // default earliest ledger sequence
    {
        auto db = Manager::instance().makeDatabase(megabytes(4), scheduler, 2, nodeParams, journal);
        EXPECT_EQ(db->earliestLedgerSeq(), kXrpLedgerEarliestSeq);
    }

    // invalid earliest_seq value
    {
        nodeParams.set("earliest_seq", "0");
        try
        {
            auto const db =
                Manager::instance().makeDatabase(megabytes(4), scheduler, 2, nodeParams, journal);
            FAIL() << "expected runtime_error for earliest_seq=0";
        }
        catch (std::runtime_error const& e)
        {
            EXPECT_STREQ(e.what(), "Invalid earliest_seq");
        }
    }

    // valid earliest_seq value
    {
        nodeParams.set("earliest_seq", "1");
        auto db = Manager::instance().makeDatabase(megabytes(4), scheduler, 2, nodeParams, journal);
        EXPECT_EQ(db->earliestLedgerSeq(), 1u);
    }
}

namespace {

/**
 * Poll until the condition holds or the deadline passes. The read thread and
 * stop() both run off the test thread.
 *
 * @param condition What to wait for.
 * @param deadline The longest to wait.
 * @return Whether the condition held before the deadline.
 */
[[nodiscard]] bool
waitFor(
    std::function<bool()> const& condition,
    std::chrono::steady_clock::duration deadline = std::chrono::seconds{5})
{
    auto const giveUp = std::chrono::steady_clock::now() + deadline;
    while (std::chrono::steady_clock::now() < giveUp)
    {
        if (condition())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return condition();
}

}  // namespace

namespace {

// Reads one record and reports whether the read threw.
bool
readThrows(Database& db, UInt256 const& key)
{
    try
    {
        db.fetchNodeObject(key);
    }
    catch (std::exception const&)
    {
        return true;
    }
    return false;
}

// A status that shows an I/O error, as RocksDB returns it.
constexpr auto kIoError = static_cast<Status>(static_cast<int>(Status::CustomCode) + 5);

}  // namespace

// Shared setup for the tests of the read health: a database over a backend whose reads throw.
struct NodeStoreReadHealthTest : public ::testing::Test
{
    NodeStoreReadHealthTest()
    {
        nodeParams.set("type", factory.getName());
        nodeParams.set("path", "read_health");
        beast::XorShiftEngine rng(kSeedValue);
        // The records are never stored, so every read reaches the backend.
        keys = createPredictableBatch(4 * Database::kMaxFailedReadKeys, rng());
        db = Manager::instance().makeDatabase(megabytes(4), scheduler, 1, nodeParams, journal);
    }

    // Fail the reads of the first count different records.
    void
    failReads(std::size_t count)
    {
        factory.arm(true);
        for (auto i = 0uz; i < count; ++i)
            EXPECT_TRUE(readThrows(*db, keys[i]->getHash()));
        factory.arm(false);
    }

    test::ThrowingBackendFactory factory;
    DummyScheduler scheduler;
    beast::Journal const journal{TestSink::instance()};
    Section nodeParams;
    Batch keys;
    std::unique_ptr<Database> db;
};

TEST_F(NodeStoreReadHealthTest, healthy_at_start)
{
    EXPECT_TRUE(db->readsHealthy());
}

// Reads of different records that throw, with no read that works in between, make the reads
// unhealthy exactly at the limit.
TEST_F(NodeStoreReadHealthTest, unhealthy_after_failures_of_different_records)
{
    failReads(Database::kMaxFailedReadKeys - 1);
    EXPECT_TRUE(db->readsHealthy());

    factory.arm(true);
    EXPECT_TRUE(readThrows(*db, keys[Database::kMaxFailedReadKeys - 1]->getHash()));
    EXPECT_FALSE(db->readsHealthy());
}

// A read that returns, even for a record that is not there, resets the count.
TEST_F(NodeStoreReadHealthTest, a_read_that_returns_resets_the_count)
{
    failReads(Database::kMaxFailedReadKeys - 1);

    EXPECT_FALSE(readThrows(*db, keys[Database::kMaxFailedReadKeys]->getHash()));
    EXPECT_TRUE(db->readsHealthy());

    // The same limit applies again after the reset.
    failReads(Database::kMaxFailedReadKeys - 1);
    EXPECT_TRUE(db->readsHealthy());
}

// One bad record fails on every read. However often it is read, it counts once, so a peer that
// asks for it cannot make the reads unhealthy.
TEST_F(NodeStoreReadHealthTest, one_bad_record_never_makes_the_reads_unhealthy)
{
    auto const bad = keys[0]->getHash();
    factory.markBad(bad);

    for (auto i = 0uz; i < 10 * Database::kMaxFailedReadKeys; ++i)
        EXPECT_TRUE(readThrows(*db, bad));

    EXPECT_TRUE(db->readsHealthy());
}

// Reads of different records that return an I/O status, as RocksDB does, make the reads
// unhealthy without an exception.
TEST_F(NodeStoreReadHealthTest, io_status_of_different_records_makes_the_reads_unhealthy)
{
    factory.armStatus(kIoError);
    for (auto i = 0uz; i < Database::kMaxFailedReadKeys - 1; ++i)
        EXPECT_FALSE(readThrows(*db, keys[i]->getHash()));
    EXPECT_TRUE(db->readsHealthy());

    EXPECT_FALSE(readThrows(*db, keys[Database::kMaxFailedReadKeys - 1]->getHash()));
    EXPECT_FALSE(db->readsHealthy());

    factory.arm(false);
    EXPECT_FALSE(readThrows(*db, keys[Database::kMaxFailedReadKeys]->getHash()));
    EXPECT_TRUE(db->readsHealthy());
}

// The same holds for the backend error status.
TEST_F(NodeStoreReadHealthTest, backend_error_status_makes_the_reads_unhealthy)
{
    factory.armStatus(Status::BackendError);
    for (auto i = 0uz; i < Database::kMaxFailedReadKeys; ++i)
        EXPECT_FALSE(readThrows(*db, keys[i]->getHash()));
    EXPECT_FALSE(db->readsHealthy());
}

// A record that does not decode (DataCorrupt) is not an error of the store, and a peer can ask for
// it as often as it likes, so any number of such reads leave the reads healthy.
TEST_F(NodeStoreReadHealthTest, data_corrupt_status_never_makes_the_reads_unhealthy)
{
    factory.armStatus(Status::DataCorrupt);
    for (auto const& key : keys)
        EXPECT_FALSE(readThrows(*db, key->getHash()));
    EXPECT_TRUE(db->readsHealthy());
}

// Bad records are below the limit while the store still reads other records.
TEST_F(NodeStoreReadHealthTest, bad_records_among_good_reads_stay_healthy)
{
    for (auto i = 0uz; i < Database::kMaxFailedReadKeys; ++i)
        factory.markBad(keys[i]->getHash());

    for (auto round = 0uz; round < 3; ++round)
    {
        for (auto i = 0uz; i < Database::kMaxFailedReadKeys; ++i)
            EXPECT_TRUE(readThrows(*db, keys[i]->getHash()));
        EXPECT_FALSE(readThrows(*db, keys[Database::kMaxFailedReadKeys + round]->getHash()));
    }

    EXPECT_TRUE(db->readsHealthy());
}

// Shared setup for the tests of the read health of a rotating store: a database over two backends,
// of which the test chooses the one whose reads fail.
struct NodeStoreRotatingReadHealthTest : public ::testing::Test
{
    NodeStoreRotatingReadHealthTest()
    {
        beast::XorShiftEngine rng(kSeedValue);
        keys = createPredictableBatch(4 * Database::kMaxFailedReadKeys, rng());
    }

    // Create an open backend. The path holds the name of the test, because the memory backends
    // of one path share their records.
    std::shared_ptr<Backend>
    makeBackend(std::string const& type, std::string const& role)
    {
        Section params;
        params.set("type", type);
        params.set(
            "path",
            std::string{"rotating_read_health_"} +
                ::testing::UnitTest::GetInstance()->current_test_info()->name() + "_" + role);
        std::shared_ptr<Backend> backend =
            Manager::instance().makeBackend(params, megabytes(4), scheduler, journal);
        backend->open();
        return backend;
    }

    // Create the rotating database over a writable and an archive backend of the given types.
    void
    makeDatabase(std::string const& writableType, std::string const& archiveType)
    {
        archive = makeBackend(archiveType, "archive");
        db = std::make_unique<DatabaseRotatingImp>(
            scheduler, 1, makeBackend(writableType, "writable"), archive, Section{}, journal);
    }

    // Fetch count different records, starting at the record first. Each fetch must throw or
    // return, as the caller expects.
    void
    fetchRecords(std::size_t first, std::size_t count, bool expectThrow)
    {
        for (auto i = first; i < first + count; ++i)
            EXPECT_EQ(readThrows(*db, keys[i]->getHash()), expectThrow);
    }

    // Fetch different records while a backend fails. The reads must become unhealthy exactly at
    // the limit.
    void
    expectUnhealthyAtLimit(bool expectThrow)
    {
        fetchRecords(0, Database::kMaxFailedReadKeys - 1, expectThrow);
        EXPECT_TRUE(db->readsHealthy());

        fetchRecords(Database::kMaxFailedReadKeys - 1, 1, expectThrow);
        EXPECT_FALSE(db->readsHealthy());
    }

    test::ThrowingBackendFactory factory;
    // The types of the backends of the tests: one that always works and one whose reads can fail.
    std::string const working = "memory";
    std::string const failing = factory.getName();
    DummyScheduler scheduler;
    beast::Journal const journal{TestSink::instance()};
    Batch keys;
    std::shared_ptr<Backend> archive;
    std::unique_ptr<Database> db;
};

// The writable backend answers "not found" for each record. That answer does not hide that the
// archive backend throws.
TEST_F(NodeStoreRotatingReadHealthTest, archive_that_throws_makes_the_reads_unhealthy)
{
    makeDatabase(working, failing);
    factory.arm(true);
    expectUnhealthyAtLimit(true);
}

// The same holds for an archive backend that returns an I/O status.
TEST_F(NodeStoreRotatingReadHealthTest, archive_that_returns_io_status_makes_the_reads_unhealthy)
{
    makeDatabase(working, failing);
    factory.armStatus(kIoError);
    expectUnhealthyAtLimit(false);
}

// The archive backend answers "not found" after each failed read of the writable backend. That
// answer does not hide that the writable backend cannot be read.
TEST_F(NodeStoreRotatingReadHealthTest, writable_that_returns_io_status_makes_the_reads_unhealthy)
{
    makeDatabase(failing, working);
    factory.armStatus(kIoError);
    expectUnhealthyAtLimit(false);
}

// A writable backend that cannot be read makes the reads unhealthy also while the archive backend
// still holds the records.
TEST_F(NodeStoreRotatingReadHealthTest, record_found_in_archive_does_not_hide_a_failed_writable)
{
    makeDatabase(failing, working);
    storeBatch(*archive, keys);
    factory.armStatus(kIoError);

    EXPECT_NE(db->fetchNodeObject(keys[0]->getHash()), nullptr);
    expectUnhealthyAtLimit(false);
}

// A fetch that reads both backends without an error resets the count.
TEST_F(NodeStoreRotatingReadHealthTest, a_fetch_without_an_error_resets_the_count)
{
    makeDatabase(working, failing);
    factory.arm(true);
    fetchRecords(0, Database::kMaxFailedReadKeys - 1, true);

    factory.arm(false);
    fetchRecords(Database::kMaxFailedReadKeys, 1, false);
    EXPECT_TRUE(db->readsHealthy());

    // The same limit applies again after the reset.
    factory.arm(true);
    expectUnhealthyAtLimit(true);
}

// Every read posted to the database completes exactly once, including reads still queued when
// stop() closes the queue and reads posted after it.
TEST(NodeStoreDatabase, stop_completes_every_read_once)
{
    DummyScheduler scheduler;
    TempDir const nodeDb;
    Section nodeParams;
    nodeParams.set("type", "memory");
    nodeParams.set("path", nodeDb.path());
    beast::Journal const journal(TestSink::instance());

    // One read thread, so a callback that blocks parks the whole queue.
    auto db = Manager::instance().makeDatabase(megabytes(4), scheduler, 1, nodeParams, journal);

    struct Outcome
    {
        std::atomic<int> calls{0};
        std::atomic<bool> null{false};
    };
    Outcome queued;
    Outcome blocked;
    Outcome late;
    std::atomic<bool> entered{false};
    std::atomic<bool> released{false};

    // ASSERT_TRUE below returns early. Release the parked callback and join the read thread
    // before the locals the callbacks capture go out of scope.
    ScopeExit const finish{[&] {
        released = true;
        db->stop();
    }};

    // The first read parks the read thread inside its callback until the test releases it.
    db->asyncFetch(UInt256{1}, 1, [&](std::shared_ptr<NodeObject> const& object) {
        entered = true;
        while (!released)
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        // The result is published before the count, so a reader that sees the count sees it.
        blocked.null = !object;
        ++blocked.calls;
    });
    ASSERT_TRUE(waitFor([&] { return entered.load(); }));

    // With the thread parked, this read stays in the queue.
    db->asyncFetch(UInt256{2}, 1, [&](std::shared_ptr<NodeObject> const& object) {
        queued.null = !object;
        ++queued.calls;
    });

    // stop() closes the queue and completes the queued read with no object, then waits for the
    // read thread, which is still parked. So it runs on its own thread.
    std::thread stopper{[&] { db->stop(); }};
    EXPECT_TRUE(waitFor([&] { return queued.calls == 1; }));
    EXPECT_TRUE(queued.null);

    // A read posted after the queue closed completes at once, on the caller's thread.
    db->asyncFetch(UInt256{3}, 1, [&](std::shared_ptr<NodeObject> const& object) {
        late.null = !object;
        ++late.calls;
    });
    EXPECT_EQ(late.calls, 1);
    EXPECT_TRUE(late.null);

    released = true;
    stopper.join();

    // The parked read completed on the read thread, and nothing ran twice.
    EXPECT_EQ(blocked.calls, 1);
    EXPECT_TRUE(blocked.null);
    EXPECT_EQ(queued.calls, 1);
    EXPECT_EQ(late.calls, 1);
}

struct DatabaseImportTest : public ::testing::TestWithParam<std::string>
{
};

TEST_P(DatabaseImportTest, same_backend)
{
    auto const type = GetParam();

    DummyScheduler scheduler;
    beast::Journal const journal(TestSink::instance());

    TempDir const srcDir;
    Section srcParams;
    srcParams.set("type", type);
    srcParams.set("path", srcDir.path());

    auto batch = createPredictableBatch(kNumObjects, kSeedValue);

    // write to source db
    {
        auto src = Manager::instance().makeDatabase(megabytes(4), scheduler, 2, srcParams, journal);
        storeBatch(*src, batch);
    }

    Batch copy;
    {
        // re-open source and import into a fresh destination
        auto src = Manager::instance().makeDatabase(megabytes(4), scheduler, 2, srcParams, journal);

        TempDir const destDir;
        Section destParams;
        destParams.set("type", type);
        destParams.set("path", destDir.path());

        auto dest =
            Manager::instance().makeDatabase(megabytes(4), scheduler, 2, destParams, journal);

        dest->importDatabase(*src);
        copy = fetchCopyOfBatch(*dest, batch);
    }

    std::ranges::sort(batch, LessThan{});
    std::ranges::sort(copy, LessThan{});
    EXPECT_EQ(batch, copy);
}

INSTANTIATE_TEST_SUITE_P(
    ImportBackends,
    DatabaseImportTest,
    ::testing::ValuesIn(importBackends()),
    [](::testing::TestParamInfo<std::string> const& info) { return info.param; });

}  // namespace xrpl::node_store
