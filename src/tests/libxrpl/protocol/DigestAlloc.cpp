#include <xrpl/protocol/digest.h>

#include <gtest/gtest.h>
#include <helpers/OpenSslAllocCounter.h>

#include <array>
#include <cstddef>
#include <cstdint>

using namespace xrpl;

namespace {

constexpr auto kHashes = 100uz;

/**
 * @brief Count the OpenSSL allocations of many hashes after a warm-up hash.
 *
 * @tparam Hasher The hasher to run.
 * @return The number of allocations of the hashes after the first.
 */
template <class Hasher>
std::uint64_t
allocationsOfManyHashes()
{
    std::array<std::uint8_t, 32> const message{};
    auto const hashOnce = [&] {
        Hasher h;
        h(message.data(), message.size());
        static_cast<void>(typename Hasher::ResultType(h));
    };
    hashOnce();
    auto const before = test::allocCount();
    for (auto i = 0uz; i < kHashes; ++i)
        hashOnce();
    return test::allocCount() - before;
}

}  // namespace

// A secure hasher never takes the context of the cache, so each of its hashes allocates.
TEST(DigestAllocTest, a_secure_hasher_allocates_for_each_hash)
{
    if (!test::allocCounterInstalled())
        GTEST_SKIP() << "OpenSSL allocations are counted only on Linux.";
    EXPECT_GE(allocationsOfManyHashes<Sha512HalfHasherS>(), kHashes);
}

// A plain hasher reuses the context of the cache, so it allocates less than a secure hasher.
TEST(DigestAllocTest, a_plain_hasher_reuses_its_context)
{
    if (!test::allocCounterInstalled())
        GTEST_SKIP() << "OpenSSL allocations are counted only on Linux.";
    EXPECT_LT(allocationsOfManyHashes<Sha512HalfHasher>(), kHashes);
}
