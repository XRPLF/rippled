#include <tests/libxrpl/helpers/OpenSslAllocCounter.h>

#include <xrpl/protocol/digest.h>

#include <gtest/gtest.h>
#include <openssl/err.h>

#include <array>
#include <cstdint>
#include <new>
#include <thread>

using namespace xrpl;

namespace {

/**
 * @brief The tests that count OpenSSL allocations or make them fail.
 *
 * On Linux with a static libxrpl, the tests fail if the counter is not installed. Other platforms
 * and a build with a shared libxrpl have no counter, so the tests skip there.
 */
class DigestAllocTest : public ::testing::Test
{
protected:
    /**
     * @brief Check that the counter is installed, or skip the test in a build without one.
     */
    void
    SetUp() override
    {
#if defined(__linux__) && !defined(XRPL_TESTS_SHARED_LIBXRPL)
        ASSERT_TRUE(test::allocCounterInstalled());
#else
        GTEST_SKIP() << "OpenSSL allocations are counted and failed only on Linux with a static "
                        "libxrpl.";
#endif
    }
};

constexpr auto kHashes = 100uz;

// The number of OpenSSL allocations of a hasher that does not take a cached context.
constexpr auto kNewContextAllocations = 2uz;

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
TEST_F(DigestAllocTest, a_secure_hasher_allocates_for_each_hash)
{
    EXPECT_GE(allocationsOfManyHashes<Sha512HalfHasherS>(), kHashes);
}

// A plain hasher reuses the context of the cache, so it allocates less than a secure hasher.
TEST_F(DigestAllocTest, a_plain_hasher_reuses_its_context)
{
    EXPECT_LT(allocationsOfManyHashes<Sha512HalfHasher>(), kHashes);
}

// A SHA-256 hasher reuses the context of its own cache.
TEST_F(DigestAllocTest, a_sha256_hasher_reuses_its_context)
{
    EXPECT_LT(allocationsOfManyHashes<Sha256Hasher>(), kHashes);
}

// A secure hasher never takes a context from the cache, so its constructor always calls
// EVP_MD_CTX_new. A plain hasher may reuse a cached context and skip that call.
TEST_F(DigestAllocTest, a_hasher_throws_bad_alloc_if_the_context_cannot_be_made)
{
    // Fetch the algorithm, so that the first allocation of the hasher is its context.
    static_cast<void>(sha512HalfS(0));
    {
        test::ScopedAllocFailure const fail(0);
        EXPECT_THROW(Sha512HalfHasherS{}, std::bad_alloc);
    }
    EXPECT_EQ(ERR_peek_error(), 0u);
    EXPECT_EQ(sha512HalfS(1), sha512Half(1));
}

// EVP_MD_CTX_new makes the first allocation. The second allocation is the context of the
// algorithm in EVP_DigestInit_ex2.
TEST_F(DigestAllocTest, a_hasher_throws_bad_alloc_if_the_algorithm_context_cannot_be_made)
{
    // Fetch the algorithm, so that the first allocation of the hasher is its context.
    static_cast<void>(sha512HalfS(0));
    {
        test::ScopedAllocFailure const fail(1);
        EXPECT_THROW(Sha512HalfHasherS{}, std::bad_alloc);
    }
    EXPECT_EQ(ERR_peek_error(), 0u);
    EXPECT_EQ(sha512HalfS(1), sha512Half(1));
}

// A plain hasher whose start fails gives its context to the cache. The next plain hasher of the
// thread takes that context and must give the right digest.
TEST_F(DigestAllocTest, a_plain_hasher_gives_the_right_digest_after_a_failed_start)
{
    // The cache of a new thread is empty, so the plain hasher calls EVP_MD_CTX_new.
    std::thread worker([] {
        // A secure hasher fetches the algorithm and leaves the cache empty.
        auto const expected = sha512HalfS(1);
        {
            test::ScopedAllocFailure const fail(1);
            EXPECT_THROW(Sha512Hasher{}, std::bad_alloc);
        }
        EXPECT_EQ(ERR_peek_error(), 0u);
        auto const before = test::allocCount();
        EXPECT_EQ(sha512Half(1), expected);
        // A hasher with a new context allocates the context and the context of the algorithm.
        EXPECT_LT(test::allocCount() - before, kNewContextAllocations);
    });
    worker.join();
}
