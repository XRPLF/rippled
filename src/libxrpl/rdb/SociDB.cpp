#include <xrpl/basics/Log.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/ServiceRegistry.h>

#include <soci/blob.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated"
#endif

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/rdb/DatabaseCon.h>
#include <xrpl/rdb/SociDB.h>

#include <soci/sqlite3/soci-sqlite3.h>  // IWYU pragma: keep

#include <sqlite3.h>

#include <format>
#include <memory>

namespace xrpl {

static auto gCheckpointPageCount = 1000;

namespace detail {

std::string
getSociSqliteInit(std::string const& name, std::string const& dir, std::string const& ext)
{
    if (name.empty())
    {
        Throw<std::runtime_error>(std::format(
            "Sqlite databases must specify a dir and a name. Name: {} Dir: {}", name, dir));
    }
    std::filesystem::path file(dir);
    if (std::filesystem::is_directory(file))
        file /= name + ext;
    return file.string();
}

std::string
getSociInit(BasicConfig const& config, std::string const& dbName)
{
    auto const& section = config.section(Sections::kSqdb);
    auto const backendName = get(section, Keys::kBackend, "sqlite");

    if (backendName != "sqlite")
        Throw<std::runtime_error>(std::format("Unsupported soci backend: {}", backendName));

    auto const path = config.legacy(Sections::kDatabasePath);
    auto const ext = dbName == "validators" || dbName == "peerfinder" ? ".sqlite" : ".db";
    return detail::getSociSqliteInit(dbName, path, ext);
}

}  // namespace detail

DBConfig::DBConfig(std::string dbPath) : connectionString_(std::move(dbPath))
{
}

DBConfig::DBConfig(BasicConfig const& config, std::string const& dbName)
    : DBConfig(detail::getSociInit(config, dbName))
{
}

std::string
DBConfig::connectionString() const
{
    return connectionString_;
}

void
DBConfig::open(soci::session& s) const
{
    s.open(soci::sqlite3, connectionString());
}

void
open(soci::session& s, BasicConfig const& config, std::string const& dbName)
{
    DBConfig(config, dbName).open(s);
}

void
open(soci::session& s, std::string const& beName, std::string const& connectionString)
{
    if (beName == "sqlite")
    {
        s.open(soci::sqlite3, connectionString);
    }
    else
    {
        Throw<std::runtime_error>(std::format("Unsupported soci backend: {}", beName));
    }
}

/**
 * Get the SQLite connection handle of a soci session.
 *
 * @param s The soci session, which must use the SQLite backend.
 * @return The SQLite connection handle, never null.
 * @throws std::logic_error if the session has no SQLite connection.
 * @note soci declares the handle as an opaque `sqlite_api::sqlite3`. It is the same C struct as
 *       the `sqlite3` that `<sqlite3.h>` declares, so this function converts it to that type.
 */
static sqlite3*
getConnection(soci::session& s)
{
    sqlite3* result = nullptr;  // NOLINT(misc-const-correctness)
    auto be = s.get_backend();
    if (auto b = dynamic_cast<soci::sqlite3_session_backend*>(be))
        result = reinterpret_cast<sqlite3*>(b->conn_);

    if (result == nullptr)
        Throw<std::logic_error>("Didn't get a database connection.");

    return result;
}

std::uint32_t
getKBUsedAll(soci::session& s)
{
    if (getConnection(s) == nullptr)
        Throw<std::logic_error>("No connection found.");
    return static_cast<size_t>(sqlite3_memory_used() / kilobytes(1));
}

std::uint32_t
getKBUsedDB(soci::session& s)
{
    // This function will have to be customized when other backends are added
    if (auto conn = getConnection(s))
    {
        int cur = 0, hiw = 0;
        sqlite3_db_status(conn, SQLITE_DBSTATUS_CACHE_USED, &cur, &hiw, 0);
        return cur / kilobytes(1);
    }
    Throw<std::logic_error>("");
    return 0;  // Silence compiler warning.
}

void
convert(soci::blob& from, std::vector<std::uint8_t>& to)
{
    to.resize(from.get_len());
    if (to.empty())
        return;
    from.read_from_start(to.data(), to.size());
}

void
convert(soci::blob& from, std::string& to)
{
    std::vector<std::uint8_t> tmp;
    convert(from, tmp);
    to.assign(tmp.begin(), tmp.end());
}

void
convert(std::vector<std::uint8_t> const& from, soci::blob& to)
{
    if (!from.empty())
    {
        to.write_from_start(from.data(), from.size());
    }
    else
    {
        to.trim(0);
    }
}

void
convert(std::string const& from, soci::blob& to)
{
    if (!from.empty())
    {
        to.write_from_start(from.data(), from.size());
    }
    else
    {
        to.trim(0);
    }
}

namespace {

/**
 * Run a thread to checkpoint the write ahead log (wal) for
 * the given soci::session every 1000 pages. This is only implemented
 * for sqlite databases.
 *
 * Note: According to: https://www.sqlite.org/wal.html#ckpt this
 * is the default behavior of sqlite. We may be able to remove this
 * class.
 */

class WALCheckpointer : public Checkpointer
{
public:
    /**
     * Create a checkpointer and install its WAL hook on the session's connection.
     *
     * @param id The id that identifies this checkpointer to the SQLite WAL hook.
     * @param session The session to checkpoint. The checkpointer does not own it.
     * @param q The job queue that runs the checkpoints.
     * @param registry The service registry that provides the journal.
     */
    WALCheckpointer(
        std::uintptr_t id,
        std::weak_ptr<soci::session> session,
        JobQueue& q,
        ServiceRegistry& registry)
        : id_(id)
        , session_(std::move(session))
        , jobQueue_(q)
        , j_(registry.getJournal("WALCheckpointer"))
    {
        if (auto [conn, keepAlive] = getConnection(); conn)
        {
            (void)keepAlive;
            // The checkpointer is identified to the C callback by an integer id
            // (resolved via checkpointerFromId) rather than a raw `this`, so it
            // cannot dangle if the checkpointer is destroyed. Passing the id
            // through sqlite's void* user-data requires an integer-to-pointer
            // cast.
            // NOLINTNEXTLINE(performance-no-int-to-ptr)
            sqlite3_wal_hook(conn, &sqliteWALHook, reinterpret_cast<void*>(id_));
        }
    }

    /**
     * Get the SQLite connection of the session, if the session still exists.
     *
     * @return The connection and a reference that keeps the session alive, or a null connection
     *         and an empty reference if the session is gone.
     * @throws std::logic_error if the session exists but has no SQLite connection.
     */
    std::pair<sqlite3*, std::shared_ptr<soci::session>>
    getConnection() const
    {
        if (auto const p = session_.lock())
        {
            return {xrpl::getConnection(*p), p};
        }
        return {nullptr, std::shared_ptr<soci::session>{}};
    }

    std::uintptr_t
    id() const override
    {
        return id_;
    }

    ~WALCheckpointer() override = default;

    void
    schedule() override
    {
        {
            std::scoped_lock const lock(mutex_);
            if (running_)
                return;
            running_ = true;
        }

        // If the Job is not added to the JobQueue then we're not running_.
        if (!jobQueue_.addJob(
                JtWal,
                "WAL",
                // If the owning DatabaseCon is destroyed, no need to checkpoint
                // or keep the checkpointer alive so use a weak_ptr to this.
                // There is a separate check in `checkpoint` for a valid
                // connection in the rare case when the DatabaseCon is destroyed
                // after locking this weak_ptr
                [wp = std::weak_ptr<Checkpointer>{shared_from_this()}] {
                    if (auto const self = wp.lock())
                        self->checkpoint();
                }))
        {
            std::scoped_lock const lock(mutex_);
            running_ = false;
        }
    }

    void
    checkpoint() override
    {
        auto [conn, keepAlive] = getConnection();
        (void)keepAlive;
        if (conn == nullptr)
            return;

        int log = 0, ckpt = 0;
        int const ret =
            sqlite3_wal_checkpoint_v2(conn, nullptr, SQLITE_CHECKPOINT_PASSIVE, &log, &ckpt);

        auto fname = sqlite3_db_filename(conn, "main");
        if (ret != SQLITE_OK)
        {
            auto const jm = (ret == SQLITE_LOCKED) ? j_.trace() : j_.warn();
            JLOG(jm) << "WAL(" << fname << "): error " << ret;
        }
        else
        {
            JLOG(j_.trace()) << "WAL(" << fname << "): frames=" << log << ", written=" << ckpt;
        }

        std::scoped_lock const lock(mutex_);
        running_ = false;
    }

protected:
    std::uintptr_t const id_;
    // session is owned by the DatabaseCon parent that holds the checkpointer.
    // It is possible (though rare) for the DatabaseCon class to be destroyed
    // before the checkpointer.
    std::weak_ptr<soci::session> session_;
    std::mutex mutex_;
    JobQueue& jobQueue_;

    bool running_ = false;
    beast::Journal const j_;

    /**
     * Schedule a checkpoint once the WAL is large enough. SQLite calls this hook after each commit.
     *
     * @param cpId The checkpointer id, passed through SQLite's user-data pointer.
     * @param conn The connection that committed.
     * @param dbName The name of the database that committed. Not used.
     * @param walSize The number of pages in the WAL.
     * @return `SQLITE_OK`, always.
     * @note If no checkpointer has the id anymore, it removes the hook from the connection.
     */
    static int
    sqliteWALHook(void* cpId, sqlite3* conn, char const* dbName, int walSize)
    {
        if (walSize >= gCheckpointPageCount)
        {
            if (auto const checkpointer =
                    checkpointerFromId(reinterpret_cast<std::uintptr_t>(cpId)))
            {
                checkpointer->schedule();
            }
            else
            {
                sqlite3_wal_hook(conn, nullptr, nullptr);
            }
        }
        return SQLITE_OK;
    }
};

}  // namespace

std::shared_ptr<Checkpointer>
makeCheckpointer(
    std::uintptr_t id,
    std::weak_ptr<soci::session> session,
    JobQueue& queue,
    ServiceRegistry& registry)
{
    return std::make_shared<WALCheckpointer>(id, std::move(session), queue, registry);
}

}  // namespace xrpl

#ifdef __clang__
#pragma clang diagnostic pop
#endif
