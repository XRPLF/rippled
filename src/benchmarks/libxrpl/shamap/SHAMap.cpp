#include <xrpl/shamap/SHAMap.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/SHAMapHash.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/nodestore/DummyScheduler.h>
#include <xrpl/nodestore/Manager.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/shamap/Family.h>
#include <xrpl/shamap/FullBelowCache.h>
#include <xrpl/shamap/SHAMapItem.h>
#include <xrpl/shamap/SHAMapMissingNode.h>
#include <xrpl/shamap/SHAMapNodeID.h>
#include <xrpl/shamap/SHAMapTreeNode.h>
#include <xrpl/shamap/TreeNodeCache.h>

#include <benchmark/benchmark.h>

#include <xrpl.pb.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {
namespace {

// Item payload size, close to a typical state entry.
constexpr std::size_t kPayloadSize = 100;

beast::Journal const kJournal{beast::Journal::getNullSink()};

// A Family with an in-memory node store. Unbacked maps never read the store. A backed map reads a
// node from it when the tree node cache does not hold the node.
class BenchFamily : public Family
{
    std::unique_ptr<node_store::Database> db_;
    TestStopwatch clock_;
    std::shared_ptr<FullBelowCache> fbCache_;
    std::shared_ptr<TreeNodeCache> tnCache_;
    node_store::DummyScheduler scheduler_;

public:
    /**
     * @brief Make a family with an empty node store.
     *
     * @param path The name of the node store. The in-memory backend keeps
     *        one table for each name, for the life of the process.
     */
    explicit BenchFamily(std::string const& path = "SHAMapBench")
        : fbCache_(std::make_shared<FullBelowCache>("bench full below", clock_, kJournal))
        , tnCache_(
              std::make_shared<TreeNodeCache>(
                  "bench tree nodes",
                  65536,
                  std::chrono::minutes{1},
                  clock_,
                  kJournal))
    {
        Section section;
        section.set(Keys::kType, "memory");
        section.set(Keys::kPath, path);
        db_ = node_store::Manager::instance().makeDatabase(
            megabytes(4), scheduler_, 1, section, kJournal);
    }

    node_store::Database&
    db() override
    {
        return *db_;
    }

    [[nodiscard]] node_store::Database const&
    db() const override
    {
        return *db_;
    }

    beast::Journal const&
    journal() override
    {
        return kJournal;
    }

    std::shared_ptr<FullBelowCache>
    getFullBelowCache() override
    {
        return fbCache_;
    }

    std::shared_ptr<TreeNodeCache>
    getTreeNodeCache() override
    {
        return tnCache_;
    }

    void
    sweep() override
    {
    }

    void
    missingNodeAcquireBySeq(std::uint32_t, UInt256 const&) override
    {
        Throw<std::runtime_error>("missing node");
    }

    void
    missingNodeAcquireByHash(UInt256 const&, std::uint32_t) override
    {
        Throw<std::runtime_error>("missing node");
    }

    /**
     * @brief Empty both caches, so a backed map reads each node from the node
     * store again.
     */
    void
    reset() override
    {
        (*fbCache_).reset();
        (*tnCache_).reset();
    }
};

BenchFamily&
family()
{
    static BenchFamily f;
    return f;
}

// Hashed keys, as in a ledger. Keys at odd indices are never inserted, so
// they serve as lookup targets that fall between items. Benchmark threads call
// this concurrently; the lock covers creation, and a returned vector is never
// modified afterward.
std::vector<UInt256> const&
keys(std::size_t n)
{
    static std::mutex mutex;
    static std::map<std::size_t, std::vector<UInt256>> cache;
    std::scoped_lock const lock(mutex);
    auto& v = cache[n];
    if (v.empty())
    {
        v.reserve(2 * n);
        for (std::uint64_t i = 0; i < 2 * n; ++i)
            v.push_back(sha512Half(i));
    }
    return v;
}

/**
 * @brief Add items with hashed keys to a map.
 *
 * @param map The map to add the items to.
 * @param n How many items to add.
 * @param payloadSize The size of the data of each item, in bytes.
 */
void
fill(SHAMap& map, std::size_t n, std::size_t payloadSize = kPayloadSize)
{
    Blob const payload(payloadSize, 0x5A);
    auto const& k = keys(n);
    for (std::size_t i = 0; i < n; ++i)
        map.addItem(SHAMapNodeType::TnAccountState, makeShamapitem(k[2 * i], makeSlice(payload)));
}

// An immutable map of `n` items, shared by every thread of a run. The lock
// covers creation, and a returned map is never modified afterward.
SHAMap const&
immutableMap(std::size_t n)
{
    static std::mutex mutex;
    static std::map<std::size_t, std::shared_ptr<SHAMap>> cache;
    std::scoped_lock const lock(mutex);
    auto& snap = cache[n];
    if (!snap)
    {
        SHAMap map(SHAMapType::STATE, family());
        map.setUnbacked();
        fill(map, n);
        snap = map.snapShot(false);
    }
    return *snap;
}

void
bmLookup(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& map = immutableMap(n);
    auto const& k = keys(n);
    // Each thread starts at a different item.
    std::size_t i = static_cast<std::size_t>(state.thread_index()) * 7919;
    for (auto const _ : state)
    {
        benchmark::DoNotOptimize(map.hasItem(k[2 * (i % n)]));
        ++i;
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(bmLookup)
    ->Name("BM_SHAMap_Lookup")
    ->Arg(100'000)
    ->Threads(1)
    ->Threads(4)
    ->Threads(8)
    ->UseRealTime();

void
bmUpperBound(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& map = immutableMap(n);
    auto const& k = keys(n);
    std::size_t i = 0;
    for (auto const _ : state)
    {
        // An absent key, so the walk has to find the next item.
        benchmark::DoNotOptimize(map.upperBound(k[(2 * (i % n)) + 1]));
        ++i;
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(bmUpperBound)->Name("BM_SHAMap_UpperBound")->Arg(100'000);

void
bmIterate(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& map = immutableMap(n);
    for (auto const _ : state)
    {
        std::size_t count = 0;
        for (auto const& item : map)
        {
            benchmark::DoNotOptimize(&item);
            ++count;
        }
        benchmark::DoNotOptimize(count);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}
BENCHMARK(bmIterate)->Name("BM_SHAMap_Iterate")->Arg(100'000)->Unit(benchmark::kMillisecond);

void
bmIteratorCopy(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& map = immutableMap(n);
    auto const it = map.upperBound(keys(n)[n + 1]);
    for (auto const _ : state)
    {
        auto copy = it;
        benchmark::DoNotOptimize(copy);
    }
}
BENCHMARK(bmIteratorCopy)->Name("BM_SHAMap_IteratorCopy")->Arg(100'000);

void
bmInsertDelete(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& k = keys(n);
    for (auto const _ : state)
    {
        SHAMap map(SHAMapType::STATE, family());
        map.setUnbacked();
        fill(map, n);
        for (std::size_t i = 0; i < n; ++i)
            map.delItem(k[2 * i]);
        benchmark::DoNotOptimize(&map);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}
BENCHMARK(bmInsertDelete)
    ->Name("BM_SHAMap_InsertDelete")
    ->Arg(100'000)
    ->Unit(benchmark::kMillisecond);

// The caps of a TMLedgerData reply. They mirror src/xrpld/overlay/detail/Tuning.h, which a
// benchmark of libxrpl cannot include.
constexpr int kSoftMaxReplyNodes = 8192;
constexpr int kHardMaxReplyNodes = 12288;
constexpr std::size_t kSoftMaxReplyBytes = megabytes(8);

// The leaf data sizes of the reply benchmark: close to a typical state entry, and large enough
// that the leaves of one reply reach kSoftMaxReplyBytes.
constexpr std::int64_t kSmallLeafBytes = 200;
constexpr std::int64_t kLargeLeafBytes = 65536;

// The map sizes of the reply benchmark. A walk of three levels from the root reaches leaves of
// both maps.
constexpr std::int64_t kSmallLeaves = 4'000;
constexpr std::int64_t kLargeLeaves = 2'000;

/**
 * @brief Counts the node data of a reply against its byte cap.
 *
 * It follows the rule of Budget in xrpld, which a benchmark of libxrpl cannot
 * include. The reply takes no node once its node data reaches the cap, so the
 * node that reaches the cap is kept.
 */
class ReplyBytes
{
public:
    /**
     * @brief Start to count against a cap.
     *
     * @param limit The bytes at which the reply takes no node.
     */
    explicit ReplyBytes(std::size_t limit) : limit_(limit)
    {
    }

    /**
     * @brief Tell whether the node data reached the cap.
     *
     * @return Whether the reply takes no node.
     */
    [[nodiscard]] bool
    isExhausted() const
    {
        return spent_ >= limit_;
    }

    /**
     * @brief Count the data of one node.
     *
     * @param amount The size of the node data, in bytes.
     */
    void
    spend(std::size_t amount)
    {
        spent_ += amount;
    }

private:
    std::size_t limit_;
    std::size_t spent_{};
};

/**
 * @brief Append one node to a reply, as for a requester that supports the
 * LedgerNodeDepth protocol feature.
 *
 * An inner node gives its ID and a leaf gives its depth.
 *
 * @param reply The reply to append to.
 * @param nodeID The position of the node in its map.
 * @param isLeaf Whether the node is a leaf.
 * @param wire The node in wire form.
 */
void
appendNode(protocol::TMLedgerData& reply, SHAMapNodeID const& nodeID, bool isLeaf, Slice wire)
{
    auto* const node = reply.add_nodes();
    node->set_nodedata(wire.data(), wire.size());
    if (isLeaf)
    {
        node->set_depth(nodeID.getDepth());
    }
    else
    {
        node->set_id(nodeID.getRawString());
    }
}

/**
 * @brief Fill a reply with one requested node and its descendants, as
 * PeerImp::processLedgerRequest() does for one node ID of a request.
 *
 * The visitor of the walk appends each node to the reply and charges its
 * bytes, and it stops the walk where the reply stops taking nodes.
 *
 * @param map The map to walk.
 * @param wanted The position of the node asked for.
 * @param fatLeaves Whether to include the leaves below `wanted`.
 * @param depth How many levels below `wanted` to include.
 * @param reply The reply to fill.
 * @return The bytes of all the nodes that the walk serialized.
 */
std::size_t
fillReply(
    SHAMap const& map,
    SHAMapNodeID const& wanted,
    bool fatLeaves,
    std::uint32_t depth,
    protocol::TMLedgerData& reply)
{
    auto serialized = 0uz;
    ReplyBytes budget{kSoftMaxReplyBytes};
    if (reply.nodes_size() >= kSoftMaxReplyNodes || budget.isExhausted())
        return serialized;

    auto const visit = [&](SHAMapNodeID const& id, bool isLeaf, Slice wire) {
        serialized += wire.size();
        appendNode(reply, id, isLeaf, wire);
        budget.spend(wire.size());
        return reply.nodes_size() < kHardMaxReplyNodes && !budget.isExhausted();
    };
    if (!map.getNodeFat(wanted, fatLeaves, depth, visit))
        Throw<std::runtime_error>("getNodeFat: the node is not in the map");
    return serialized;
}

/**
 * @brief One map of the reply benchmark, held in memory and in a node store.
 */
struct ReplyFixture
{
    BenchFamily family;
    // Holds each of its nodes in memory, so a walk of it does no fetch.
    SHAMap map;
    SHAMapHash rootHash;

    /**
     * @brief Build the map and write its nodes to the node store.
     *
     * @param leafBytes The size of the data of each item, in bytes.
     * @param items How many items the map holds.
     */
    ReplyFixture(std::size_t leafBytes, std::size_t items)
        : family("SHAMapBenchReply_" + std::to_string(leafBytes) + "_" + std::to_string(items))
        , map(SHAMapType::STATE, family)
    {
        fill(map, items, leafBytes);
        map.flushDirty(NodeObjectType::AccountNode);
        rootHash = map.getHash();
    }

    /**
     * @brief Load the map from the node store with an empty tree node cache,
     * so each node that a walk of it reads is a fetch.
     *
     * @param loaded Receives the map. It holds only its root.
     * @return The map in `loaded`.
     */
    SHAMap const&
    load(std::optional<SHAMap>& loaded)
    {
        // The previous map goes first, so the cache holds the last reference to its nodes.
        loaded.reset();
        family.reset();
        auto& map = loaded.emplace(SHAMapType::STATE, rootHash.asUInt256(), family);
        if (!map.fetchRoot(rootHash, nullptr))
            Throw<std::runtime_error>("the root is not in the node store");
        return map;
    }
};

/**
 * @brief Get the fixture for a leaf size and a map size.
 *
 * @param leafBytes The size of the data of each item, in bytes.
 * @param items How many items the map holds.
 * @return The fixture, which lives until the process exits.
 */
ReplyFixture&
replyFixture(std::size_t leafBytes, std::size_t items)
{
    static std::mutex mutex;
    static std::map<std::pair<std::size_t, std::size_t>, std::unique_ptr<ReplyFixture>> cache;
    std::scoped_lock const lock(mutex);
    auto& fixture = cache[{leafBytes, items}];
    if (!fixture)
        fixture = std::make_unique<ReplyFixture>(leafBytes, items);
    return *fixture;
}

void
bmGetNodeFatReply(benchmark::State& state)
{
    auto const leafBytes = static_cast<std::size_t>(state.range(0));
    auto const items = static_cast<std::size_t>(state.range(1));
    auto const fromStore = state.range(2) != 0;
    auto const depth = static_cast<std::uint32_t>(state.range(3));
    auto const fatLeaves = state.range(4) != 0;

    auto& fixture = replyFixture(leafBytes, items);
    SHAMapNodeID const root;
    std::optional<SHAMap> loaded;
    SHAMap const* map = &fixture.map;

    // Each iteration builds the same reply, so one pass outside the timed loop gives the counters.
    {
        if (fromStore)
            map = &fixture.load(loaded);
        auto const fetchesBefore = fixture.family.db().getFetchTotalCount();
        protocol::TMLedgerData reply;
        auto const serialized = fillReply(*map, root, fatLeaves, depth, reply);
        auto const fetches = fixture.family.db().getFetchTotalCount() - fetchesBefore;

        auto leaves = 0uz;
        auto replyBytes = 0uz;
        for (auto const& node : reply.nodes())
        {
            if (node.has_depth())
                ++leaves;
            replyBytes += node.nodedata().size();
        }
        state.counters["nodes"] = static_cast<double>(reply.nodes_size());
        state.counters["leaves"] = static_cast<double>(leaves);
        state.counters["reply_bytes"] = static_cast<double>(replyBytes);
        state.counters["serialized_bytes"] = static_cast<double>(serialized);
        state.counters["fetches"] = static_cast<double>(fetches);
    }

    for (auto const _ : state)
    {
        if (fromStore)
        {
            state.PauseTiming();
            map = &fixture.load(loaded);
            state.ResumeTiming();
        }

        // The timed region covers the walk, the reply, and the release of the reply.
        protocol::TMLedgerData reply;
        benchmark::DoNotOptimize(fillReply(*map, root, fatLeaves, depth, reply));
        benchmark::DoNotOptimize(&reply);
    }
}

// The arguments are the leaf data size, the map size, whether the map is loaded from the node
// store, the query depth, and fatLeaves.
BENCHMARK(bmGetNodeFatReply)
    ->Name("BM_SHAMap_GetNodeFatReply")
    ->ArgNames({"leaf", "items", "store", "depth", "fat"})
    ->ArgsProduct({{kSmallLeafBytes}, {kSmallLeaves}, {0, 1}, {1, 3}, {1}})
    ->ArgsProduct({{kLargeLeafBytes}, {kLargeLeaves}, {0, 1}, {3}, {1}})
    ->ArgsProduct({{kSmallLeafBytes}, {kSmallLeaves}, {0, 1}, {3}, {0}})
    ->Unit(benchmark::kMicrosecond);

}  // namespace
}  // namespace xrpl
