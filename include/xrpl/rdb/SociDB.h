#pragma once

/**
 * An embedded database wrapper with an intuitive, type-safe interface.
 *
 * This collection of classes let's you access embedded SQLite databases
 * using C++ syntax that is very similar to regular SQL.
 */

#include <soci/blob.h>
#include <soci/session.h>

#include <memory>
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated"
#endif

#include <xrpl/core/JobQueue.h>
#include <xrpl/core/ServiceRegistry.h>

#define SOCI_USE_BOOST

#include <cstdint>
#include <string>
#include <vector>

namespace sqlite_api {
struct sqlite3;
}  // namespace sqlite_api

namespace xrpl {

class BasicConfig;

/**
 * DBConfig is used when a client wants to delay opening a soci::session after
 * parsing the config parameters. If a client want to open a session
 * immediately, use the free function "open" below.
 */
class DBConfig
{
    std::string connectionString_;
    explicit DBConfig(std::string dbPath);

public:
    DBConfig(BasicConfig const& config, std::string const& dbName);
    [[nodiscard]] std::string
    connectionString() const;
    void
    open(soci::session& s) const;
};

/**
 * Open a soci session.
 *
 * @param s Session to open.
 *
 * @param config Parameters to pick the soci backend and how to connect to that
 *               backend.
 *
 * @param dbName Name of the database. This has different meaning for different
 *               backends. Sometimes it is part of a filename (sqlite3),
 *               other times it is a database name (postgresql).
 */
void
open(soci::session& s, BasicConfig const& config, std::string const& dbName);

/**
 * Open a soci session.
 *
 * @param s Session to open.
 * @param beName Backend name.
 * @param connectionString Connection string to forward to soci::open.
 *        see the soci::open documentation for how to use this.
 *
 */
void
open(soci::session& s, std::string const& beName, std::string const& connectionString);

/**
 * Get the memory that SQLite uses in this process, over all connections.
 *
 * @param s A soci session that uses the SQLite backend.
 * @return The memory in kilobytes, as reported by `sqlite3_memory_used()`.
 * @throws std::logic_error if the session has no SQLite connection.
 */
std::uint32_t
getKBUsedAll(soci::session& s);

/**
 * Get the memory that the page cache of one SQLite connection uses.
 *
 * @param s A soci session that uses the SQLite backend.
 * @return The memory in kilobytes, as reported by `SQLITE_DBSTATUS_CACHE_USED`.
 * @throws std::logic_error if the session has no SQLite connection.
 */
std::uint32_t
getKBUsedDB(soci::session& s);

/**
 * Copy the bytes of a blob into a vector.
 *
 * @param from The blob to read.
 * @param to The vector that receives the bytes. Its size becomes the length of the blob.
 */
void
convert(soci::blob& from, std::vector<std::uint8_t>& to);

/**
 * Copy the bytes of a blob into a string.
 *
 * @param from The blob to read.
 * @param to The string that receives the bytes. Its size becomes the length of the blob.
 */
void
convert(soci::blob& from, std::string& to);

/**
 * Write the bytes of a vector into a blob, from its start.
 *
 * @param from The bytes to write.
 * @param to The blob to write. If `from` is empty, the blob is trimmed to length 0.
 * @note A blob that is longer than `from` keeps its remaining bytes.
 */
void
convert(std::vector<std::uint8_t> const& from, soci::blob& to);

/**
 * Write the bytes of a string into a blob, from its start.
 *
 * @param from The bytes to write.
 * @param to The blob to write. If `from` is empty, the blob is trimmed to length 0.
 * @note A blob that is longer than `from` keeps its remaining bytes.
 */
void
convert(std::string const& from, soci::blob& to);

/**
 * The number of pages in the WAL at which a checkpointer schedules a checkpoint.
 *
 * It is an `int` because SQLite reports the number of pages in the WAL as an `int`.
 */
inline constexpr int kCheckpointPageCount = 1000;

class Checkpointer : public std::enable_shared_from_this<Checkpointer>
{
public:
    virtual std::uintptr_t
    id() const = 0;
    virtual ~Checkpointer() = default;

    virtual void
    schedule() = 0;

    /**
     * Run a passive WAL checkpoint on the database, if it is still open.
     *
     * @note It logs the result and marks the checkpointer as not running, so that the next
     *       `schedule()` call can add a new job.
     */
    virtual void
    checkpoint() = 0;
};

/**
 * Returns a new checkpointer which makes checkpoints of a
 * soci database every checkpointPageCount pages, using a job on the job queue.
 *
 * The checkpointer contains references to the session and job queue
 * and so must outlive them both.
 */
std::shared_ptr<Checkpointer>
makeCheckpointer(std::uintptr_t id, std::weak_ptr<soci::session>, JobQueue&, ServiceRegistry&);

}  // namespace xrpl

#ifdef __clang__
#pragma clang diagnostic pop
#endif
