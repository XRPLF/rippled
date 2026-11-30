#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/TaggedCache.ipp>  // IWYU pragma: keep
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/nodestore/Backend.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/nodestore/Scheduler.h>
#include <xrpl/nodestore/WriteStats.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {
class Section;
}  // namespace xrpl

namespace xrpl::node_store {

/**
 * Persistency layer for NodeObject
 *
 * A Node is a ledger object which is uniquely identified by a key, which is
 * the 256-bit hash of the body of the node. The payload is a variable length
 * block of serialized data.
 *
 * All ledger data is stored as node objects and as such, needs to be persisted
 * between launches. Furthermore, since the set of node objects will in
 * general be larger than the amount of available memory, purged node objects
 * which are later accessed must be retrieved from the node store.
 *
 * @see NodeObject
 */
class Database
{
public:
    Database() = delete;

    /**
     * Construct the node store.
     *
     * @param scheduler The scheduler to use for performing asynchronous tasks.
     * @param readThreads The number of asynchronous read threads to create.
     * @param config The configuration settings
     * @param journal Destination for logging output.
     */
    Database(Scheduler& scheduler, int readThreads, Section const& config, beast::Journal j);

    /**
     * Destroy the node store.
     * All pending operations are completed, pending writes flushed,
     * and files closed before this returns.
     */
    virtual ~Database();

    /**
     * Retrieve the name associated with this backend.
     * This is used for diagnostics and may not reflect the actual path
     * or paths used by the underlying backend.
     */
    virtual std::string
    getName() const = 0;

    /**
     * Import objects from another database.
     */
    virtual void
    importDatabase(Database& source) = 0;

    /**
     * Retrieve the estimated number of pending write operations.
     * This is used for diagnostics.
     */
    virtual std::int32_t
    getWriteLoad() const = 0;

    /**
     * Get backend write-path statistics, if the backend measures them.
     *
     * @return The statistics, or std::nullopt when the backend does not
     *         measure its writes.
     */
    [[nodiscard]] virtual std::optional<WriteStats>
    getWriteStats() const = 0;

    /**
     * Store the object.
     *
     * The caller's Blob parameter is overwritten.
     *
     * @param type The type of object.
     * @param data The payload of the object. The caller's
     *             variable is overwritten.
     * @param hash The 256-bit hash of the payload data.
     * @param ledgerSeq The sequence of the ledger the object belongs to.
     *
     * @return `true` if the object was stored?
     */
    virtual void
    store(NodeObjectType type, Blob&& data, UInt256 const& hash, std::uint32_t ledgerSeq) = 0;

    /**
     * Check if two ledgers are in the same database
     *
     * If these two sequence numbers map to the same database,
     * the result of a fetch with either sequence number would
     * be identical.
     *
     * @param s1 The first sequence number
     * @param s2 The second sequence number
     *
     * @return 'true' if both ledgers would be in the same DB
     */
    virtual bool
    isSameDB(std::uint32_t s1, std::uint32_t s2) = 0;

    virtual void
    sync() = 0;

    /**
     * Fetch a node object.
     * If the object is known to be not in the database, isn't found in the
     * database during the fetch, or failed to load correctly during the fetch,
     * `nullptr` is returned.
     *
     * @note This can be called concurrently.
     * @param hash The key of the object to retrieve.
     * @param ledgerSeq The sequence of the ledger where the object is stored.
     * @param fetchType the type of fetch, synchronous or asynchronous.
     * @return The object, or nullptr if it couldn't be retrieved.
     */
    std::shared_ptr<NodeObject>
    fetchNodeObject(
        UInt256 const& hash,
        std::uint32_t ledgerSeq = 0,
        FetchType fetchType = FetchType::Synchronous,
        bool duplicate = false);

    /**
     * Fetch an object without waiting.
     * If I/O is required to determine whether or not the object is present,
     * `false` is returned. Otherwise, `true` is returned and `object` is set
     * to refer to the object, or `nullptr` if the object is not present.
     * If I/O is required, the I/O is scheduled and `true` is returned
     *
     * @note This can be called concurrently.
     * @note The callback must not throw. It runs on a read thread, or on the
     *       caller's thread once the queue is closed, which includes the
     *       stop() call made from the destructor.
     * @param hash The key of the object to retrieve
     * @param ledgerSeq The sequence of the ledger where the
     *         object is stored.
     * @param callback Callback function when read completes
     */
    virtual void
    asyncFetch(
        UInt256 const& hash,
        std::uint32_t ledgerSeq,
        std::function<void(std::shared_ptr<NodeObject> const&)>&& callback);

    /**
     * Remove expired entries from the positive and negative caches.
     */
    virtual void
    sweep() = 0;

    /**
     * Gather statistics pertaining to read and write activities.
     *
     * @param obj Json object reference into which to place counters.
     */
    std::uint64_t
    getStoreCount() const
    {
        return storeCount_;
    }

    /**
     * Total number of fetches attempted, whether or not they found anything.
     *
     * @return The running count for the lifetime of this process.
     */
    std::uint64_t
    getFetchTotalCount() const
    {
        return fetchTotalCount_;
    }

    /**
     * Number of fetches that found the object.
     *
     * Divide by getFetchTotalCount() to get the read hit rate.
     *
     * @return The running count for the lifetime of this process.
     */
    std::uint64_t
    getFetchHitCount() const
    {
        return fetchHitCount_;
    }

    std::uint64_t
    getStoreSize() const
    {
        return storeSz_;
    }

    /**
     * Cumulative time spent in backend fetches, in microseconds.
     *
     * Divide by getFetchTotalCount() to get the mean read latency. That mean
     * is what separates a cold store from a warm one: a warm store reads in
     * single-digit microseconds, a cold one in low hundreds.
     *
     * Accumulated in nanoseconds and converted here, so the total is exact to
     * within one microsecond however fast the reads are. Truncated rather than
     * rounded: reads totalling under a microsecond read as 0 until they sum
     * past 1000 ns.
     *
     * @return The running microsecond total for the lifetime of this process.
     */
    std::uint64_t
    getFetchDurationUs() const
    {
        return fetchDurationNs_ / kNanosecondsPerMicrosecond;
    }

    /**
     * Cumulative time spent in backend stores, in microseconds.
     *
     * Divide by getStoreCount() to get the mean write latency. This includes
     * any time the backend spent waiting for its own internal locks, so it is
     * wall time per store, not service time.
     *
     * Same accumulate-in-nanoseconds, convert-on-read contract as
     * getFetchDurationUs().
     *
     * @return The running microsecond total for the lifetime of this process.
     */
    std::uint64_t
    getStoreDurationUs() const
    {
        return storeDurationNs_ / kNanosecondsPerMicrosecond;
    }

    /**
     * Total payload bytes returned by successful fetches.
     *
     * @return The running byte total for the lifetime of this process.
     */
    std::uint64_t
    getFetchSize() const
    {
        return fetchSz_;
    }

    void
    getCountsJson(json::Value& obj);

    /**
     * Returns the number of file descriptors the database expects to need
     */
    int
    fdRequired() const
    {
        return fdRequired_;
    }

    virtual void
    stop();

    bool
    isStopping() const;

    /**
     * @return The earliest ledger sequence allowed
     */
    [[nodiscard]] std::uint32_t
    earliestLedgerSeq() const noexcept
    {
        return earliestLedgerSeq_;
    }

protected:
    beast::Journal const j_;
    Scheduler& scheduler_;
    int fdRequired_{0};

    // The default is XRP_LEDGER_EARLIEST_SEQ (32570) to match the XRP ledger
    // network's earliest allowed ledger sequence. Can be set through the
    // configuration file using the 'earliest_seq' field under the 'node_db'
    // stanza. If specified, the value must be greater than zero.
    // Only unit tests or alternate
    // networks should change this value.
    std::uint32_t const earliestLedgerSeq_;

    // The maximum number of requests a thread extracts from the queue in an
    // attempt to minimize the overhead of mutex acquisition. This is an
    // advanced tunable, via the config file. The default value is 4.
    int const requestBundle_;

    void
    storeStats(std::uint64_t count, std::uint64_t sz)
    {
        XRPL_ASSERT(count <= sz, "xrpl::node_store::Database::storeStats : valid inputs");
        storeCount_ += count;
        storeSz_ += sz;
    }

    /**
     * Add the wall time of one backend store to the cumulative total.
     *
     * Each concrete store path times only its backend call, so the total
     * reflects disk work and excludes cache bookkeeping.
     *
     * Takes the raw duration rather than a converted integer, so every caller
     * accumulates at the same resolution. See storeDurationNs_ for the
     * accumulate-then-convert contract.
     *
     * @param elapsed Wall time of the completed backend store.
     */
    void
    storeDurationStats(std::chrono::steady_clock::duration elapsed)
    {
        storeDurationNs_ += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
    }

    // Called by the public import function
    void
    importInternal(Backend& dstBackend, Database& srcDB);

    /**
     * Fold an imported database's read counters into this one's.
     *
     * @param fetches Number of completed fetches to add.
     * @param hits Number of those fetches that found their object.
     * @param durationUs Wall time of those fetches, in microseconds. Scaled up
     *        to nanoseconds internally to match the accumulator's unit.
     */
    void
    updateFetchMetrics(uint64_t fetches, uint64_t hits, uint64_t durationUs)
    {
        fetchTotalCount_ += fetches;
        fetchHitCount_ += hits;
        fetchDurationNs_ += durationUs * kNanosecondsPerMicrosecond;
    }

private:
    std::atomic<std::uint64_t> storeCount_{0};
    std::atomic<std::uint64_t> storeSz_{0};
    std::atomic<std::uint64_t> fetchTotalCount_{0};

    /**
     * Fetches that found the object.
     *
     * 64-bit because a 32-bit counter wraps on a long-lived node, which
     * silently corrupts the read hit rate.
     */
    std::atomic<std::uint64_t> fetchHitCount_{0};

    /**
     * Payload bytes returned by successful fetches.
     *
     * 64-bit for the same reason: at production read rates 32 bits wraps
     * in under an hour.
     */
    std::atomic<std::uint64_t> fetchSz_{0};

    /**
     * Divisor converting the nanosecond accumulators to microseconds.
     *
     * Named rather than inline so the two accessors and updateFetchMetrics()
     * cannot drift onto different scale factors.
     */
    static constexpr std::uint64_t kNanosecondsPerMicrosecond = 1000;

    /**
     * Wall time spent in backend fetches, in nanoseconds.
     *
     * Written by fetchNodeObject(), which times the whole fetch including a
     * cache lookup that misses.
     *
     * Nanoseconds, the clock's own resolution, because a warm store answers a
     * read in a few hundred of them. Accumulating here and converting once, in
     * getFetchDurationUs(), keeps the total exact to within one microsecond
     * regardless of how fast the reads are. A 64-bit nanosecond counter spans
     * roughly 584 years, so it cannot wrap on any real node.
     */
    std::atomic<std::uint64_t> fetchDurationNs_{0};

    /**
     * Wall time spent in backend stores, in nanoseconds.
     *
     * Written by each concrete store path via storeDurationStats(), which
     * times only the backend call. Nanoseconds for the same
     * accumulate-then-convert reason as fetchDurationNs_.
     */
    std::atomic<std::uint64_t> storeDurationNs_{0};

    mutable std::mutex readLock_;
    std::condition_variable readCondVar_;

    // reads to do
    std::map<
        UInt256,
        std::vector<
            std::pair<std::uint32_t, std::function<void(std::shared_ptr<NodeObject> const&)>>>>
        read_;

    std::atomic<bool> readStopping_ = false;
    std::atomic<int> readThreads_ = 0;
    std::atomic<int> runningThreads_ = 0;

    virtual std::shared_ptr<NodeObject>
    fetchNodeObject(
        UInt256 const& hash,
        std::uint32_t ledgerSeq,
        FetchReport& fetchReport,
        bool duplicate) = 0;

    /**
     * Visit every object in the database
     * This is usually called during import.
     *
     * @note This routine will not be called concurrently with itself
     *       or other methods.
     * @see importDatabase
     */
    virtual void
    forEach(std::function<void(std::shared_ptr<NodeObject>)> f) = 0;

    void
    threadEntry();
};

}  // namespace xrpl::node_store
