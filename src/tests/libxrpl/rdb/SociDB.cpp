#include <xrpl/rdb/SociDB.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/beast/insight/NullCollector.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/json/json_value.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>
#include <helpers/TestServiceRegistry.h>
#include <soci/blob.h>
#include <soci/into.h>
#include <soci/session.h>
#include <soci/sqlite3/soci-sqlite3.h>
#include <soci/transaction.h>
#include <soci/use.h>

#include <sqlite3.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl::test {

namespace {

/**
 * The number of WAL pages at which the WAL hook of a checkpointer acts.
 */
constexpr int kCheckpointPageCount = 1000;

/**
 * An id that no checkpointer of a `DatabaseCon` has, because those ids count up from 0.
 */
constexpr std::uintptr_t kUnregisteredId = std::numeric_limits<std::uintptr_t>::max();

/**
 * A performance log that records nothing.
 */
class NullPerfLog : public perf::PerfLog
{
public:
    void
    rpcStart(std::string_view, std::uint64_t) override
    {
    }

    void
    rpcFinish(std::string_view, std::uint64_t) override
    {
    }

    void
    rpcError(std::string_view, std::uint64_t) override
    {
    }

    void
    jobQueue(JobType const) override
    {
    }

    void
    jobStart(JobType const, Microseconds, SteadyTimePoint, int) override
    {
    }

    void
    jobFinish(JobType const, Microseconds, int) override
    {
    }

    [[nodiscard]] json::Value
    countersJson() const override
    {
        return {};
    }

    [[nodiscard]] json::Value
    currentJson() const override
    {
        return {};
    }

    void
    resizeJobs(int const) override
    {
    }

    void
    rotate() override
    {
    }
};

/**
 * A service registry whose journals write every message, from trace level up, to one sink.
 */
class CaptureServiceRegistry : public TestServiceRegistry
{
    CaptureSink sink_{beast::Severity::Trace};

public:
    /**
     * Get a journal that writes to the capture sink.
     *
     * @param name The name of the journal. Not used.
     * @return The journal.
     */
    beast::Journal
    getJournal(std::string const& name) override
    {
        (void)name;
        return beast::Journal{sink_};
    }

    /**
     * Get the messages that the journals wrote.
     *
     * @return The messages, one per line.
     */
    [[nodiscard]] std::string
    messages() const
    {
        return sink_.messages();
    }
};

/**
 * The values of the message that a successful checkpoint logs.
 */
struct CheckpointLog
{
    std::string file;
    int frames = 0;
    int written = 0;
};

/**
 * Parse the message that a successful checkpoint logs.
 *
 * @param messages The captured log messages.
 * @return The values of the message, or nullopt if there is no such message.
 */
std::optional<CheckpointLog>
parseCheckpointLog(std::string const& messages)
{
    static std::regex const kPattern{R"(WAL\((.*)\): frames=(\d+), written=(\d+))"};
    std::smatch match;
    if (!std::regex_search(messages, match, kPattern))
        return std::nullopt;
    return CheckpointLog{
        .file = match[1].str(),
        .frames = std::stoi(match[2].str()),
        .written = std::stoi(match[3].str()),
    };
}

/**
 * Get the SQLite connection handle of a soci session.
 *
 * @param session The session, which must be open on the SQLite backend.
 * @return The connection handle, or nullptr if the session has no SQLite backend.
 */
sqlite3*
getConnection(soci::session& session)
{
    auto const* const backend =
        dynamic_cast<soci::sqlite3_session_backend const*>(session.get_backend());
    return backend != nullptr ? reinterpret_cast<sqlite3*>(backend->conn_) : nullptr;
}

/**
 * Remove the WAL hook of a connection.
 *
 * @param conn The connection.
 * @return The user data of the hook that was installed, as an integer. It is 0 if no hook was
 *         installed.
 */
std::uintptr_t
removeWalHook(sqlite3* conn)
{
    return reinterpret_cast<std::uintptr_t>(sqlite3_wal_hook(conn, nullptr, nullptr));
}

/**
 * A SQLite database in WAL mode in a temporary directory, with what a checkpointer needs.
 */
class SociDBWal : public ::testing::Test
{
protected:
    TempDir tempDir_;
    std::filesystem::path const dbPath_{tempDir_.file("wal.db")};
    CaptureServiceRegistry registry_;
    NullPerfLog perfLog_;
    // The queue has no threads, because the tests call `checkpoint()` directly.
    JobQueue jobQueue_{
        0,
        beast::insight::NullCollector::make(),
        registry_.getJournal("JobQueue"),
        registry_.getLogs(),
        perfLog_};
    std::shared_ptr<soci::session> session_ = std::make_shared<soci::session>();

    void
    SetUp() override
    {
        open(*session_, "sqlite", dbPath_.string());
        std::string mode;
        *session_ << "PRAGMA journal_mode=WAL;", soci::into(mode);
        ASSERT_EQ(mode, "wal");
        *session_ << "CREATE TABLE Data (Id INTEGER PRIMARY KEY, Value TEXT NOT NULL);";
    }

    /**
     * Insert rows in one transaction.
     *
     * @param rows The number of rows.
     * @param valueSize The size of the text value of each row, in bytes.
     */
    void
    insertRows(int rows, std::size_t valueSize)
    {
        std::string const value(valueSize, 'x');
        soci::transaction tr(*session_);
        for (int i = 0; i < rows; ++i)
            *session_ << "INSERT INTO Data (Value) VALUES (:value);", soci::use(value);
        tr.commit();
    }

    /**
     * Get the size that the database file has when it holds every page of the database.
     *
     * @return The size in bytes.
     */
    std::uintmax_t
    fullDatabaseSize()
    {
        std::uintmax_t pageCount = 0;
        std::uintmax_t pageSize = 0;
        *session_ << "PRAGMA page_count;", soci::into(pageCount);
        *session_ << "PRAGMA page_size;", soci::into(pageSize);
        return pageCount * pageSize;
    }
};

}  // namespace

TEST(SociDB, blob_vector_round_trip)
{
    soci::session session;
    open(session, "sqlite", ":memory:");

    // The bytes include 0x00 and 0xFF.
    std::vector<std::uint8_t> bytes(256);
    std::ranges::iota(bytes, std::uint8_t{0});

    soci::blob blob(session);
    convert(bytes, blob);
    EXPECT_EQ(blob.get_len(), bytes.size());

    std::vector<std::uint8_t> vectorResult;
    convert(blob, vectorResult);
    EXPECT_EQ(vectorResult, bytes);

    std::string stringResult;
    convert(blob, stringResult);
    EXPECT_EQ(stringResult, std::string(bytes.begin(), bytes.end()));
}

TEST(SociDB, blob_string_round_trip)
{
    soci::session session;
    open(session, "sqlite", ":memory:");

    using namespace std::string_literals;
    std::string const text = "first\0second\xff"s;

    soci::blob blob(session);
    convert(text, blob);
    EXPECT_EQ(blob.get_len(), text.size());

    std::string stringResult;
    convert(blob, stringResult);
    EXPECT_EQ(stringResult, text);

    std::vector<std::uint8_t> vectorResult;
    convert(blob, vectorResult);
    EXPECT_EQ(vectorResult, std::vector<std::uint8_t>(text.begin(), text.end()));
}

TEST(SociDB, blob_empty_input_trims_the_blob)
{
    soci::session session;
    open(session, "sqlite", ":memory:");

    std::vector<std::uint8_t> const bytes{1, 2, 3};
    // The results start with content, to show that an empty blob clears them.
    std::vector<std::uint8_t> vectorResult{9};
    std::string stringResult{"content"};

    soci::blob vectorBlob(session);
    convert(bytes, vectorBlob);
    ASSERT_EQ(vectorBlob.get_len(), bytes.size());
    convert(std::vector<std::uint8_t>{}, vectorBlob);
    EXPECT_EQ(vectorBlob.get_len(), 0u);
    convert(vectorBlob, vectorResult);
    EXPECT_TRUE(vectorResult.empty());

    soci::blob stringBlob(session);
    convert(std::string{"abc"}, stringBlob);
    ASSERT_EQ(stringBlob.get_len(), 3u);
    convert(std::string{}, stringBlob);
    EXPECT_EQ(stringBlob.get_len(), 0u);
    convert(stringBlob, stringResult);
    EXPECT_TRUE(stringResult.empty());
}

TEST(SociDB, blob_shorter_input_keeps_the_remaining_bytes)
{
    soci::session session;
    open(session, "sqlite", ":memory:");

    soci::blob vectorBlob(session);
    convert(std::vector<std::uint8_t>{1, 2, 3, 4}, vectorBlob);
    convert(std::vector<std::uint8_t>{8, 9}, vectorBlob);
    std::vector<std::uint8_t> vectorResult;
    convert(vectorBlob, vectorResult);
    EXPECT_EQ(vectorResult, (std::vector<std::uint8_t>{8, 9, 3, 4}));

    soci::blob stringBlob(session);
    convert(std::string{"abcd"}, stringBlob);
    convert(std::string{"yz"}, stringBlob);
    std::string stringResult;
    convert(stringBlob, stringResult);
    EXPECT_EQ(stringResult, "yzcd");
}

TEST_F(SociDBWal, checkpoint_writes_the_wal_frames_to_the_database)
{
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session_, jobQueue_, registry_);
    insertRows(100, 100);

    // All the pages are in the WAL, so the database file is not complete.
    auto const fullSize = fullDatabaseSize();
    auto const sizeBefore = std::filesystem::file_size(dbPath_);
    ASSERT_LT(sizeBefore, fullSize);
    ASSERT_FALSE(parseCheckpointLog(registry_.messages()));

    checkpointer->checkpoint();

    EXPECT_EQ(std::filesystem::file_size(dbPath_), fullSize);

    auto const log = parseCheckpointLog(registry_.messages());
    ASSERT_TRUE(log.has_value()) << registry_.messages();
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) has_value() is asserted above.
    auto const& entry = *log;
    EXPECT_GT(entry.frames, 0);
    EXPECT_EQ(entry.written, entry.frames);
    // SQLite reports the path with its symbolic links resolved.
    EXPECT_EQ(std::filesystem::weakly_canonical(entry.file), std::filesystem::canonical(dbPath_));
}

TEST_F(SociDBWal, checkpoint_without_session_does_nothing)
{
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session_, jobQueue_, registry_);
    insertRows(100, 100);
    auto const sizeBefore = std::filesystem::file_size(dbPath_);
    auto const walPath = dbPath_.string() + "-wal";
    ASSERT_GT(std::filesystem::file_size(walPath), 0u);

    // A second connection keeps the WAL file on disk when the session closes.
    soci::session reader;
    open(reader, "sqlite", dbPath_.string());
    int rows = 0;
    reader << "SELECT COUNT(*) FROM Data;", soci::into(rows);
    ASSERT_EQ(rows, 100);

    session_.reset();
    checkpointer->checkpoint();

    EXPECT_EQ(std::filesystem::file_size(dbPath_), sizeBefore);
    EXPECT_FALSE(parseCheckpointLog(registry_.messages()));
}

TEST_F(SociDBWal, wal_hook_stays_below_the_page_count)
{
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session_, jobQueue_, registry_);
    auto* const conn = getConnection(*session_);
    ASSERT_NE(conn, nullptr);

    insertRows(10, 100);

    int frames = 0;
    ASSERT_EQ(
        sqlite3_wal_checkpoint_v2(conn, nullptr, SQLITE_CHECKPOINT_PASSIVE, &frames, nullptr),
        SQLITE_OK);
    ASSERT_GT(frames, 0);
    ASSERT_LT(frames, kCheckpointPageCount);

    EXPECT_EQ(removeWalHook(conn), kUnregisteredId);
}

TEST_F(SociDBWal, wal_hook_without_checkpointer_removes_itself)
{
    // No checkpointer has this id in the collection that the hook searches.
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session_, jobQueue_, registry_);
    auto* const conn = getConnection(*session_);
    ASSERT_NE(conn, nullptr);

    // Each row needs more than one page, so one commit puts enough pages in the WAL.
    insertRows(kCheckpointPageCount, 5000);

    int frames = 0;
    ASSERT_EQ(
        sqlite3_wal_checkpoint_v2(conn, nullptr, SQLITE_CHECKPOINT_PASSIVE, &frames, nullptr),
        SQLITE_OK);
    ASSERT_GE(frames, kCheckpointPageCount);

    EXPECT_EQ(removeWalHook(conn), 0u);
}

}  // namespace xrpl::test
