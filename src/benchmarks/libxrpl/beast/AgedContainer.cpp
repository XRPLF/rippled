#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/hardened_hash.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/clock/manual_clock.h>
#include <xrpl/beast/container/aged_container_utility.h>
#include <xrpl/beast/container/aged_map.h>
#include <xrpl/beast/container/aged_unordered_map.h>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {
namespace {

using namespace std::chrono_literals;

using BaseClock = std::chrono::steady_clock;
using Clock = beast::ManualClock<BaseClock>;
using Mapped = std::uint64_t;

// The key and the hash are those of the hash router.
using UnorderedMap = beast::AgedUnorderedMap<UInt256, Mapped, BaseClock, HardenedHash<StrongHash>>;
using OrderedMap = beast::AgedMap<UInt256, Mapped>;

/**
 * Get random keys. The keys at even positions go into the containers, and the keys at odd
 * positions stay out of them.
 *
 * @param count The number of keys of each kind.
 * @return The keys. The list is valid for the life of the program.
 */
std::vector<UInt256> const&
keys(std::size_t count)
{
    static std::map<std::size_t, std::vector<UInt256>> cache;
    auto& result = cache[count];
    if (result.empty())
    {
        std::mt19937_64 engine(count);
        result.resize(2 * count);
        for (auto& key : result)
        {
            for (auto& byte : key)
            {
                byte =
                    unsafeCast<std::uint8_t>(engine() & std::numeric_limits<std::uint8_t>::max());
            }
        }
    }
    return result;
}

/**
 * Insert the keys at even positions into a container, each one tick of the clock later.
 *
 * @tparam Map The container type.
 * @param map The container to fill.
 * @param clock The clock of the container.
 * @param count The number of keys.
 */
template <class Map>
void
fill(Map& map, Clock& clock, std::size_t count)
{
    auto const& k = keys(count);
    for (auto i = 0uz; i < count; ++i)
    {
        clock.advance(1ms);
        map.emplace(k[2 * i], i);
    }
}

/**
 * Get the iterators to the elements of a container in a random order.
 *
 * @tparam Map The container type.
 * @param map The container.
 * @return The iterators.
 */
template <class Map>
std::vector<typename Map::Iterator>
shuffledIterators(Map& map)
{
    std::vector<typename Map::Iterator> result;
    result.reserve(map.size());
    for (auto iter = map.begin(); iter != map.end(); ++iter)
        result.push_back(iter);
    std::ranges::shuffle(result, std::mt19937_64(map.size()));
    return result;
}

/**
 * Measure the insertion of new keys into an empty container.
 *
 * @tparam Map The container type.
 * @param state The benchmark state. The argument is the number of keys.
 */
template <class Map>
void
bmInsert(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& k = keys(n);
    Clock clock;
    for (auto const _ : state)
    {
        std::optional<Map> map(std::in_place, clock);
        for (auto i = 0uz; i < n; ++i)
            map->emplace(k[2 * i], i);
        state.PauseTiming();
        map.reset();
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}

/**
 * Measure the insertion of a key that the container already has.
 *
 * @tparam Map The container type.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map>
void
bmInsertExisting(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& k = keys(n);
    Clock clock;
    Map map(clock);
    fill(map, clock, n);
    auto i = 0uz;
    for (auto const _ : state)
    {
        benchmark::DoNotOptimize(map.emplace(k[2 * i], i));
        if (++i == n)
            i = 0;
    }
    state.SetItemsProcessed(state.iterations());
}

/**
 * Measure the lookup of a key.
 *
 * @tparam Map The container type.
 * @tparam Hit true to look for keys that the container has, false for keys that it does not have.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map, bool Hit>
void
bmFind(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    auto const& k = keys(n);
    Clock clock;
    Map map(clock);
    fill(map, clock, n);
    auto i = 0uz;
    for (auto const _ : state)
    {
        benchmark::DoNotOptimize(map.find(k[(2 * i) + (Hit ? 0 : 1)]));
        if (++i == n)
            i = 0;
    }
    state.SetItemsProcessed(state.iterations());
}

/**
 * Measure touch() on an iterator, with the elements in a random order.
 *
 * @tparam Map The container type.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map>
void
bmTouch(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    Clock clock;
    Map map(clock);
    fill(map, clock, n);
    auto const iters = shuffledIterators(map);
    auto i = 0uz;
    for (auto const _ : state)
    {
        map.touch(iters[i]);
        if (++i == n)
            i = 0;
    }
    state.SetItemsProcessed(state.iterations());
}

/**
 * Measure erase() on an iterator, with the elements in a random order.
 *
 * @tparam Map The container type.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map>
void
bmErase(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    Clock clock;
    Map map(clock);
    // The vector outlives the loop body so that the timer does not measure its release.
    std::vector<typename Map::Iterator> iters;
    for (auto const _ : state)
    {
        state.PauseTiming();
        fill(map, clock, n);
        iters = shuffledIterators(map);
        state.ResumeTiming();
        for (auto const& iter : iters)
            map.erase(iter);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}

/**
 * Measure expire() when each element is too old.
 *
 * @tparam Map The container type.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map>
void
bmExpire(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    Clock clock;
    Map map(clock);
    for (auto const _ : state)
    {
        state.PauseTiming();
        fill(map, clock, n);
        clock.advance(1h);
        state.ResumeTiming();
        benchmark::DoNotOptimize(beast::expire(map, 1s));
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}

/**
 * Measure a walk over the elements in the order of their age.
 *
 * @tparam Map The container type.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map>
void
bmIterateByAge(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    Clock clock;
    Map map(clock);
    fill(map, clock, n);
    for (auto const _ : state)
    {
        Mapped sum = 0;
        for (auto const& value : map.chronological)
            sum += value.second;
        benchmark::DoNotOptimize(sum);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
}

// The memory that the containers have at this time, and the largest size of one object.
std::size_t gLiveBytes = 0;
std::size_t gNodeBytes = 0;

/**
 * An allocator that counts the bytes that a container has.
 *
 * @tparam T The type to allocate.
 */
template <class T>
struct CountingAllocator
{
    // Required by std::allocator_traits.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using value_type = T;

    CountingAllocator() = default;

    template <class U>
    CountingAllocator(CountingAllocator<U> const&) noexcept
    {
    }

    /**
     * Allocate storage and count it.
     *
     * @param count The number of objects.
     * @return The storage.
     */
    T*
    allocate(std::size_t count)
    {
        gLiveBytes += count * sizeof(T);
        // An array is for the buckets. A single object is a node.
        if (count == 1)
            gNodeBytes = std::max(gNodeBytes, sizeof(T));
        return std::allocator<T>().allocate(count);
    }

    /**
     * Free storage and remove it from the count.
     *
     * @param pointer The storage.
     * @param count The number of objects.
     */
    void
    deallocate(T* pointer, std::size_t count) noexcept
    {
        gLiveBytes -= count * sizeof(T);
        std::allocator<T>().deallocate(pointer, count);
    }

    template <class U>
    bool
    operator==(CountingAllocator<U> const&) const noexcept
    {
        return true;
    }
};

using CountedValue = std::pair<UInt256 const, Mapped>;
using CountedUnorderedMap = beast::AgedUnorderedMap<
    UInt256,
    Mapped,
    BaseClock,
    HardenedHash<StrongHash>,
    std::equal_to<UInt256>,
    CountingAllocator<CountedValue>>;
using CountedOrderedMap =
    beast::AgedMap<UInt256, Mapped, BaseClock, std::less<UInt256>, CountingAllocator<CountedValue>>;

/**
 * Report the memory that a container asks of its allocator. The time is not of interest.
 *
 * @tparam Map The container type, which must have a CountingAllocator.
 * @param state The benchmark state. The argument is the number of elements.
 */
template <class Map>
void
bmMemory(benchmark::State& state)
{
    auto const n = static_cast<std::size_t>(state.range(0));
    Clock clock;
    for (auto const _ : state)
    {
        gLiveBytes = 0;
        gNodeBytes = 0;
        Map map(clock);
        fill(map, clock, n);
        state.counters["node_bytes"] = static_cast<double>(gNodeBytes);
        state.counters["bytes_per_element"] =
            static_cast<double>(gLiveBytes) / static_cast<double>(n);
    }
}

/**
 * Register the benchmarks of one container type.
 *
 * @tparam Map The container type.
 * @tparam CountedMap The same container type with a CountingAllocator.
 * @param name The name of the container type in the names of the benchmarks.
 */
template <class Map, class CountedMap>
void
registerBenchmarks(std::string const& name)
{
    auto const add = [&name](char const* operation, void (*function)(benchmark::State&)) {
        return benchmark::RegisterBenchmark("BM_" + name + "_" + operation, function)
            ->Arg(1'000)
            ->Arg(100'000)
            ->Arg(1'000'000);
    };
    add("Insert", &bmInsert<Map>);
    add("InsertExisting", &bmInsertExisting<Map>);
    add("FindHit", &bmFind<Map, true>);
    add("FindMiss", &bmFind<Map, false>);
    add("Touch", &bmTouch<Map>);
    add("Erase", &bmErase<Map>);
    add("Expire", &bmExpire<Map>);
    add("IterateByAge", &bmIterateByAge<Map>);
    add("Memory", &bmMemory<CountedMap>)->Iterations(1);
}

// Registers the benchmarks before main() runs.
[[maybe_unused]] bool const kRegistered = [] {
    registerBenchmarks<UnorderedMap, CountedUnorderedMap>("AgedUnorderedMap");
    registerBenchmarks<OrderedMap, CountedOrderedMap>("AgedMap");
    return true;
}();

}  // namespace
}  // namespace xrpl
