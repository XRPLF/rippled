#include <xrpl/protocol/digest.h>

#include <xrpl/basics/safe_cast.h>

#include <benchmark/benchmark.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace xrpl {
namespace {

// Each benchmark runs with 1, 8 and 16 threads. The reported time is per iteration and per thread.

// The size of a SHAMap inner node message: a 4-byte prefix and 16 child hashes of 32 bytes.
constexpr std::size_t kPrefixSize = 4;
constexpr std::size_t kChildren = 16;
constexpr std::size_t kChildHashSize = 32;
constexpr std::size_t kInnerNodeSize = kPrefixSize + (kChildren * kChildHashSize);

/**
 * @brief Return the input bytes for the benchmarks.
 *
 * @return An inner-node-sized buffer with fixed content.
 */
std::array<std::uint8_t, kInnerNodeSize> const&
input()
{
    static auto const kInput = [] {
        std::array<std::uint8_t, kInnerNodeSize> a{};
        for (auto i = 0uz; i < a.size(); ++i)
            a[i] = unsafeCast<std::uint8_t>((i * 31) & 0xff);
        return a;
    }();
    return kInput;
}

/**
 * @brief Hash the first bytes of the input in one update, once per iteration.
 *
 * @tparam Hasher The hasher type.
 * @param state The benchmark state. Its first argument is the number of bytes.
 */
template <class Hasher>
void
hashOneUpdate(benchmark::State& state)
{
    auto const size = static_cast<std::size_t>(state.range(0));
    for (auto const _ : state)
    {
        Hasher h;
        h(input().data(), size);
        benchmark::DoNotOptimize(static_cast<Hasher::ResultType>(h));
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * size));
}

/**
 * @brief Hash the input in 17 updates, the way SHAMapInnerNode::updateHash does.
 *
 * @tparam Hasher The hasher type.
 * @param state The benchmark state.
 */
template <class Hasher>
void
hashInnerNode(benchmark::State& state)
{
    for (auto const _ : state)
    {
        Hasher h;
        h(input().data(), kPrefixSize);
        for (auto i = 0uz; i < kChildren; ++i)
            h(input().data() + kPrefixSize + (i * kChildHashSize), kChildHashSize);
        benchmark::DoNotOptimize(static_cast<Hasher::ResultType>(h));
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * kInnerNodeSize));
}

BENCHMARK_TEMPLATE(hashOneUpdate, Sha512Hasher)
    ->Arg(64)
    ->Arg(kInnerNodeSize)
    ->Threads(1)
    ->Threads(8)
    ->Threads(16);
BENCHMARK_TEMPLATE(hashOneUpdate, Sha256Hasher)
    ->Arg(64)
    ->Arg(kInnerNodeSize)
    ->Threads(1)
    ->Threads(8)
    ->Threads(16);
BENCHMARK_TEMPLATE(hashOneUpdate, Ripemd160Hasher)
    ->Arg(64)
    ->Arg(kInnerNodeSize)
    ->Threads(1)
    ->Threads(8)
    ->Threads(16);
BENCHMARK_TEMPLATE(hashInnerNode, Sha512Hasher)->Threads(1)->Threads(8)->Threads(16);
BENCHMARK_TEMPLATE(hashInnerNode, Sha256Hasher)->Threads(1)->Threads(8)->Threads(16);
BENCHMARK_TEMPLATE(hashInnerNode, Ripemd160Hasher)->Threads(1)->Threads(8)->Threads(16);

}  // namespace
}  // namespace xrpl
