#include <tests/libxrpl/helpers/OpenSslAllocCounter.h>

#include <xrpl/protocol/digest.h>

#include <gtest/gtest.h>
#include <openssl/err.h>

#include <array>
#include <cstdint>
#include <new>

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

// A secure hasher never takes a context from the cache, so its constructor always calls
// EVP_MD_CTX_new. A plain hasher may reuse a cached context and skip that call.
TEST(DigestAllocTest, a_hasher_throws_bad_alloc_if_the_context_cannot_be_made)
{
    if (!test::allocCounterInstalled())
        GTEST_SKIP() << "OpenSSL allocations are failed only on Linux.";
    {
        test::ScopedAllocFailure const fail(0);
        EXPECT_THROW(Sha512HalfHasherS{}, std::bad_alloc);
    }
    EXPECT_EQ(ERR_peek_error(), 0u);
    EXPECT_EQ(sha512HalfS(1), sha512Half(1));
}

// EVP_MD_CTX_new makes the first allocation. The second allocation is the context of the
// algorithm in EVP_DigestInit_ex2.
TEST(DigestAllocTest, a_hasher_throws_bad_alloc_if_the_algorithm_context_cannot_be_made)
{
    if (!test::allocCounterInstalled())
        GTEST_SKIP() << "OpenSSL allocations are failed only on Linux.";
    // Make the error state of this thread, so that raising the allocation error cannot allocate.
    ERR_raise(ERR_LIB_USER, 1);
    ERR_clear_error();
    {
        test::ScopedAllocFailure const fail(1);
        EXPECT_THROW(Sha512HalfHasherS{}, std::bad_alloc);
    }
    EXPECT_EQ(ERR_peek_error(), 0u);
    EXPECT_EQ(sha512HalfS(1), sha512Half(1));
}
