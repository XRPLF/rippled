#include <xrpl/core/HashRouter.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/safe_cast.h>

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

namespace xrpl {
namespace {

using namespace std::chrono_literals;

// More keys than the router holds at one time, so that a key has expired when it comes again.
constexpr std::size_t kKeyCount = 1'000'000;

/**
 * Get random message hashes.
 *
 * @return The hashes. The list is valid for the life of the program.
 */
std::vector<UInt256> const&
keys()
{
    static std::vector<UInt256> const kKeys = [] {
        // A fixed seed gives the same hashes in each run.
        // NOLINTNEXTLINE(bugprone-random-generator-seed)
        std::mt19937_64 engine(kKeyCount);
        std::vector<UInt256> result(kKeyCount);
        for (auto& key : result)
        {
            for (auto& byte : key)
            {
                byte =
                    unsafeCast<std::uint8_t>(engine() & std::numeric_limits<std::uint8_t>::max());
            }
        }
        return result;
    }();
    return kKeys;
}

/**
 * Measure the calls that the overlay makes for one message that comes from a number of peers.
 *
 * The clock moves 1 ms for each message and an entry expires after 300 s, so the router holds
 * 300'000 entries when the measurement starts.
 *
 * @param state The benchmark state. The argument is the number of peers that send the message.
 */
void
bmMessage(benchmark::State& state)
{
    auto const peers = static_cast<HashRouter::PeerShortID>(state.range(0));
    auto const& k = keys();
    TestStopwatch clock;
    HashRouter router(HashRouter::Setup(), clock);

    auto i = 0uz;
    auto const message = [&] {
        clock.advance(1ms);
        auto const& key = k[i];
        if (++i == kKeyCount)
            i = 0;
        // The first peer brings a new hash. The other peers bring a hash that the router has.
        auto flags = HashRouterFlags::UNDEFINED;
        benchmark::DoNotOptimize(router.shouldProcess(key, 1, flags, 10s));
        for (HashRouter::PeerShortID peer = 2; peer <= peers; ++peer)
            benchmark::DoNotOptimize(router.addSuppressionPeer(key, peer));
        benchmark::DoNotOptimize(router.shouldRelay(key));
    };

    for (auto warm = 0uz; warm < 300'000; ++warm)
        message();
    for (auto const _ : state)
        message();
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(bmMessage)->Name("BM_HashRouter_Message")->Arg(1)->Arg(4)->Arg(8);

}  // namespace
}  // namespace xrpl
