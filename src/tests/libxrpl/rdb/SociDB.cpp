#include <xrpl/rdb/SociDB.h>

#include <tests/libxrpl/helpers/CaptureSink.h>
#include <tests/libxrpl/helpers/PerfLogStub.h>
#include <tests/libxrpl/helpers/TestServiceRegistry.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/beast/core/LexicalCast.h>
#include <xrpl/beast/insight/NullCollector.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/JobQueue.h>

#include <gtest/gtest.h>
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
#include <utility>
#include <vector>

namespace xrpl::test {

namespace {

/**
 * An id that no checkpointer of a `DatabaseCon` has, because those ids count up from 0.
 *
 * It has the type of the `id` parameter of `makeCheckpointer`, which SQLite keeps in a `void*`.
 */
constexpr std::uintptr_t kUnregisteredId = std::numeric_limits<std::uintptr_t>::max();

/**
 * The number of rows that a test inserts to put a few frames in the WAL.
 */
constexpr std::size_t kRowCount = 100;

/**
 * The size of the text value of each of those rows, in bytes.
 */
constexpr std::size_t kRowValueSize = 100;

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
    getJournal([[maybe_unused]] std::string const& name) override
    {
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
 * @return The values of the message, or nullopt if there is no such message or if one of its
 *         numbers does not fit in an `int`.
 */
std::optional<CheckpointLog>
parseCheckpointLog(std::string const& messages)
{
    static std::regex const kPattern{R"(WAL\((.*)\): frames=(\d+), written=(\d+))"};
    std::smatch match;
    if (!std::regex_search(messages, match, kPattern))
        return std::nullopt;
    // The result is built in place, so the return statement copies or moves nothing.
    std::optional<CheckpointLog> log{std::in_place};
    log->file = match[1].str();
    if (!beast::lexicalCastChecked(log->frames, match[2].str()) ||
        !beast::lexicalCastChecked(log->written, match[3].str()))
    {
        log.reset();
    }
    return log;
}

/**
 * Get the SQLite connection handle of a soci session.
 *
 * @param session The session, which must be open on the SQLite backend.
 * @return The connection handle, or nullptr if the session has no SQLite backend.
 * @note soci declares the handle as an opaque `sqlite_api::sqlite3`, a type that is not related
 *       to the `sqlite3` of `<sqlite3.h>` but names the same C struct. Only `reinterpret_cast`
 *       converts between pointers to them.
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
 * The name of the soci backend of every session of the tests.
 */
constexpr char const* kSqliteBackend = "sqlite";

/**
 * An open session on an in-memory SQLite database, for the blob conversions.
 */
struct SociDbBlob : ::testing::Test
{
    soci::session session;

    /**
     * Open the session.
     */
    SociDbBlob()
    {
        open(session, kSqliteBackend, ":memory:");
    }
};

/**
 * A SQLite database in WAL mode in a temporary directory, with what a checkpointer needs.
 */
struct SociDbWal : ::testing::Test
{
    TempDir tempDir;
    std::filesystem::path const dbPath{tempDir.file("wal.db")};
    CaptureServiceRegistry registry;
    PerfLogStub perfLog;
    // The queue has no threads, because the tests call `checkpoint()` directly.
    JobQueue jobQueue{
        0,
        beast::insight::NullCollector::make(),
        registry.getJournal("JobQueue"),
        registry.getLogs(),
        perfLog};
    std::shared_ptr<soci::session> session = std::make_shared<soci::session>();

    /**
     * Open the database in WAL mode and create the table of the tests.
     */
    SociDbWal()
    {
        openWalDatabase();
    }

    /**
     * Open the database, set WAL mode and create the table of the tests.
     *
     * @note A constructor cannot use `ASSERT_*`, so this check is in a function. gtest does not
     *       run a test after a fatal failure in the constructor of its fixture.
     */
    void
    openWalDatabase()
    {
        open(*session, kSqliteBackend, dbPath.string());
        std::string mode;
        *session << "PRAGMA journal_mode=WAL;", soci::into(mode);
        ASSERT_EQ(mode, "wal");
        *session << "CREATE TABLE Data (Id INTEGER PRIMARY KEY, Value TEXT NOT NULL);";
    }

    /**
     * Insert rows in one transaction.
     *
     * @param rows The number of rows.
     * @param valueSize The size of the text value of each row, in bytes.
     */
    void
    insertRows(std::size_t rows, std::size_t valueSize) const
    {
        std::string const value(valueSize, 'x');
        soci::transaction tr(*session);
        for (auto i = 0uz; i < rows; ++i)
            *session << "INSERT INTO Data (Value) VALUES (:value);", soci::use(value);
        tr.commit();
    }

    /**
     * Get the size that the database file has when it holds every page of the database.
     *
     * @return The size in bytes.
     */
    std::uintmax_t
    fullDatabaseSize() const
    {
        std::uintmax_t pageCount = 0;
        std::uintmax_t pageSize = 0;
        *session << "PRAGMA page_count;", soci::into(pageCount);
        *session << "PRAGMA page_size;", soci::into(pageSize);
        return pageCount * pageSize;
    }
};

}  // namespace

TEST_F(SociDbBlob, vector_round_trip)
{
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

TEST_F(SociDbBlob, string_round_trip)
{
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

TEST_F(SociDbBlob, empty_input_trims_the_blob)
{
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

TEST_F(SociDbBlob, shorter_input_keeps_the_remaining_bytes)
{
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

TEST_F(SociDbWal, checkpoint_writes_the_wal_frames_to_the_database)
{
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session, jobQueue, registry);
    insertRows(kRowCount, kRowValueSize);

    // All the pages are in the WAL, so the database file is not complete.
    auto const fullSize = fullDatabaseSize();
    auto const sizeBefore = std::filesystem::file_size(dbPath);
    ASSERT_LT(sizeBefore, fullSize);
    ASSERT_FALSE(parseCheckpointLog(registry.messages()));

    checkpointer->checkpoint();

    EXPECT_EQ(std::filesystem::file_size(dbPath), fullSize);

    auto const log = parseCheckpointLog(registry.messages());
    ASSERT_TRUE(log.has_value()) << registry.messages();
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) has_value() is asserted above.
    auto const& entry = *log;
    EXPECT_GT(entry.frames, 0);
    EXPECT_EQ(entry.written, entry.frames);
    // SQLite reports the path with its symbolic links resolved.
    EXPECT_EQ(std::filesystem::weakly_canonical(entry.file), std::filesystem::canonical(dbPath));
}

TEST_F(SociDbWal, checkpoint_without_session_does_nothing)
{
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session, jobQueue, registry);
    insertRows(kRowCount, kRowValueSize);
    auto const sizeBefore = std::filesystem::file_size(dbPath);
    auto const walPath = std::filesystem::path{dbPath}.concat("-wal");
    ASSERT_GT(std::filesystem::file_size(walPath), 0u);

    // A second connection keeps the WAL file on disk when the session closes.
    soci::session reader;
    open(reader, kSqliteBackend, dbPath.string());
    std::size_t rows = 0;
    reader << "SELECT COUNT(*) FROM Data;", soci::into(rows);
    ASSERT_EQ(rows, kRowCount);

    session.reset();
    auto const messagesBefore = registry.messages();
    checkpointer->checkpoint();

    EXPECT_EQ(std::filesystem::file_size(dbPath), sizeBefore);
    EXPECT_EQ(registry.messages(), messagesBefore);
}

TEST_F(SociDbWal, wal_hook_stays_below_the_page_count)
{
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session, jobQueue, registry);
    auto* const conn = getConnection(*session);
    ASSERT_NE(conn, nullptr);

    insertRows(10, kRowValueSize);

    int frames = 0;
    ASSERT_EQ(
        sqlite3_wal_checkpoint_v2(conn, nullptr, SQLITE_CHECKPOINT_PASSIVE, &frames, nullptr),
        SQLITE_OK);
    ASSERT_GT(frames, 0);
    ASSERT_LT(frames, kCheckpointPageCount);

    EXPECT_EQ(removeWalHook(conn), kUnregisteredId);
}

TEST_F(SociDbWal, wal_hook_without_checkpointer_removes_itself)
{
    // No checkpointer has this id in the collection that the hook searches.
    auto const checkpointer = makeCheckpointer(kUnregisteredId, session, jobQueue, registry);
    auto* const conn = getConnection(*session);
    ASSERT_NE(conn, nullptr);

    // Each row needs more than one page, so one commit puts enough pages in the WAL.
    // The braces make the compiler reject a page count that does not fit in the row count.
    insertRows(std::size_t{kCheckpointPageCount}, 5000);

    int frames = 0;
    ASSERT_EQ(
        sqlite3_wal_checkpoint_v2(conn, nullptr, SQLITE_CHECKPOINT_PASSIVE, &frames, nullptr),
        SQLITE_OK);
    ASSERT_GE(frames, kCheckpointPageCount);

    EXPECT_EQ(removeWalHook(conn), 0u);
}

}  // namespace xrpl::test
