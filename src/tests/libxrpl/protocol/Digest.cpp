#include <xrpl/protocol/digest.h>

#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>

#include <boost/algorithm/string/case_conv.hpp>

#include <gtest/gtest.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace xrpl;

namespace {

/**
 * @brief A message from the published test vectors and its digests.
 */
struct DigestVector
{
    std::string name;       // The test name suffix.
    std::string text;       // The message is this text, repeated.
    std::size_t repeat;     // How often the text is repeated.
    std::string sha256;     // The expected SHA-256 digest, in hex.
    std::string sha512;     // The expected SHA-512 digest, in hex.
    std::string ripemd160;  // The expected RIPEMD-160 digest, in hex.
};

/**
 * @brief Return the test vectors.
 *
 * The messages are the example messages of FIPS 180-2 (Appendix B for SHA-256, Appendix C for
 * SHA-512) and of the RIPEMD-160 page of Bosselaers. These documents do not give a digest for each
 * pair of message and algorithm. All digests agree with a second implementation.
 *
 * @return The test vectors.
 */
std::vector<DigestVector> const&
vectors()
{
    static std::vector<DigestVector> const kVectors = {
        {
            .name = "empty",
            .text = "",
            .repeat = 1,
            .sha256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            .sha512 = "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                      "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e",
            .ripemd160 = "9c1185a5c5e9fc54612808977ee8f548b2258d31",
        },
        {
            .name = "abc",
            .text = "abc",
            .repeat = 1,
            .sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            .sha512 = "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                      "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
            .ripemd160 = "8eb208f7e05d987a9b044a8e98c6b087f15a0bfc",
        },
        {
            .name = "bits448",
            .text = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
            .repeat = 1,
            .sha256 = "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            .sha512 = "204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c335"
                      "96fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445",
            .ripemd160 = "12a053384a9c0c88e405a06c27dcf49ada62eb2b",
        },
        {
            .name = "bits896",
            .text = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                    "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
            .repeat = 1,
            .sha256 = "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
            .sha512 = "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
                      "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
            .ripemd160 = "6f3fa39b6b503c384f919a49a7aa5c2c08bdfb45",
        },
        {
            .name = "million_a",
            .text = "a",
            .repeat = 1000000,
            .sha256 = "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
            .sha512 = "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
                      "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b",
            .ripemd160 = "52783243c1697bdbe16d37f97f68f08325dc1528",
        },
    };
    return kVectors;
}

/**
 * @brief Return the bytes of a test vector message.
 *
 * @param v The test vector.
 * @return The text of the vector, repeated.
 */
std::vector<std::uint8_t>
messageOf(DigestVector const& v)
{
    std::vector<std::uint8_t> m;
    m.reserve(v.text.size() * v.repeat);
    for (auto i = 0uz; i < v.repeat; ++i)
        m.append_range(v.text);
    return m;
}

/**
 * @brief Finish a hasher and return its digest as text.
 *
 * @tparam Hasher The hasher type.
 * @param h The hasher. It is finished afterwards.
 * @return The digest in lowercase hex.
 */
template <class Hasher>
std::string
hexDigest(Hasher& h)
{
    return boost::algorithm::to_lower_copy(strHex(static_cast<Hasher::ResultType>(h)));
}

/**
 * @brief Hash a message in pieces.
 *
 * @tparam Hasher The hasher type.
 * @param m The message.
 * @param cuts The offsets where a new piece starts, in increasing order.
 * @return The digest in lowercase hex.
 */
template <class Hasher>
std::string
hashInPieces(std::vector<std::uint8_t> const& m, std::vector<std::size_t> const& cuts)
{
    Hasher h;
    std::size_t pos = 0;
    for (auto const cut : cuts)
    {
        h(m.data() + pos, cut - pos);
        pos = cut;
    }
    h(m.data() + pos, m.size() - pos);
    return hexDigest(h);
}

/**
 * @brief Hash a message in one update.
 *
 * @tparam Hasher The hasher type.
 * @param m The message.
 * @return The digest in lowercase hex.
 */
template <class Hasher>
std::string
hashWhole(std::vector<std::uint8_t> const& m)
{
    return hashInPieces<Hasher>(m, {});
}

/**
 * @brief Hash a message with OpenSSL EVP, as an independent reference.
 *
 * @param name The OpenSSL name of the digest.
 * @param m The message.
 * @return The digest in lowercase hex.
 */
std::string
referenceDigest(char const* name, std::vector<std::uint8_t> const& m)
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> out{};
    unsigned int size = 0;
    std::unique_ptr<EVP_MD, decltype(&EVP_MD_free)> const md(
        EVP_MD_fetch(nullptr, name, nullptr), &EVP_MD_free);
    bool const ok =
        md != nullptr && EVP_Digest(m.data(), m.size(), out.data(), &size, md.get(), nullptr) == 1;
    if (!ok)
        return "EVP_Digest failed";
    return boost::algorithm::to_lower_copy(strHex(out.begin(), out.begin() + size));
}

/**
 * @brief Return random bytes.
 *
 * @param rng The random number generator.
 * @param size The number of bytes.
 * @return The bytes.
 */
std::vector<std::uint8_t>
randomBytes(std::mt19937_64& rng, std::size_t size)
{
    std::vector<std::uint8_t> m(size);
    std::ranges::generate(m, [&rng] { return unsafeCast<std::uint8_t>(rng() & 0xff); });
    return m;
}

/**
 * @brief Return random split points for a message.
 *
 * @param rng The random number generator.
 * @param size The size of the message.
 * @return Up to 19 offsets in increasing order, each between 0 and size.
 */
std::vector<std::size_t>
randomCuts(std::mt19937_64& rng, std::size_t size)
{
    std::vector<std::size_t> cuts(rng() % 20);
    std::ranges::generate(cuts, [&] { return static_cast<std::size_t>(rng() % (size + 1)); });
    std::ranges::sort(cuts);
    return cuts;
}

/**
 * @brief A hasher type with the OpenSSL name of its digest.
 *
 * @tparam Hasher The hasher type.
 */
template <class Hasher>
struct HasherInfo;

template <>
struct HasherInfo<Sha256Hasher>
{
    static constexpr char const* kName = "SHA256";
};

template <>
struct HasherInfo<Sha512Hasher>
{
    static constexpr char const* kName = "SHA512";
};

template <>
struct HasherInfo<Ripemd160Hasher>
{
    static constexpr char const* kName = "RIPEMD160";
};

}  // namespace

struct DigestVectorTest : ::testing::TestWithParam<DigestVector>
{
};

TEST_P(DigestVectorTest, sha256)
{
    auto const m = messageOf(GetParam());
    EXPECT_EQ(hashWhole<Sha256Hasher>(m), GetParam().sha256);
}

TEST_P(DigestVectorTest, sha512)
{
    auto const m = messageOf(GetParam());
    EXPECT_EQ(hashWhole<Sha512Hasher>(m), GetParam().sha512);
}

TEST_P(DigestVectorTest, ripemd160)
{
    auto const m = messageOf(GetParam());
    EXPECT_EQ(hashWhole<Ripemd160Hasher>(m), GetParam().ripemd160);
}

TEST_P(DigestVectorTest, one_byte_per_update)
{
    auto const m = messageOf(GetParam());
    if (m.size() > 1000)
        GTEST_SKIP() << "Only the short vectors are fed one byte at a time.";
    std::vector<std::size_t> cuts;
    for (auto i = 1uz; i < m.size(); ++i)
        cuts.push_back(i);
    EXPECT_EQ(hashInPieces<Sha256Hasher>(m, cuts), GetParam().sha256);
    EXPECT_EQ(hashInPieces<Sha512Hasher>(m, cuts), GetParam().sha512);
    EXPECT_EQ(hashInPieces<Ripemd160Hasher>(m, cuts), GetParam().ripemd160);
}

INSTANTIATE_TEST_SUITE_P(
    Digest,
    DigestVectorTest,
    ::testing::ValuesIn(vectors()),
    [](::testing::TestParamInfo<DigestVector> const& info) { return info.param.name; });

template <class Hasher>
struct DigestTest : ::testing::Test
{
};

using HasherTypes = ::testing::Types<Sha256Hasher, Sha512Hasher, Ripemd160Hasher>;
TYPED_TEST_SUITE(DigestTest, HasherTypes);

// Every message size up to more than two SHA-512 blocks, split at every offset, so that each
// branch of the buffering and of the padding (one or two final blocks) runs.
TYPED_TEST(DigestTest, every_split_point)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(1);
    for (auto size = 0uz; size <= 300; ++size)
    {
        auto const m = randomBytes(rng, size);
        auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);
        ASSERT_EQ(hashWhole<TypeParam>(m), expected) << "size " << size;
        for (auto cut = 0uz; cut <= size; ++cut)
        {
            ASSERT_EQ(hashInPieces<TypeParam>(m, {cut}), expected)
                << "size " << size << ", cut " << cut;
        }
    }
}

TYPED_TEST(DigestTest, random_pieces)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(2);
    for (auto i = 0uz; i < 2000; ++i)
    {
        auto const m = randomBytes(rng, rng() % 4097);
        auto const cuts = randomCuts(rng, m.size());
        ASSERT_EQ(
            hashInPieces<TypeParam>(m, cuts), referenceDigest(HasherInfo<TypeParam>::kName, m))
            << "size " << m.size();
    }
}

TYPED_TEST(DigestTest, move_continues_the_message)
{
    static_assert(std::is_nothrow_move_constructible_v<TypeParam>);
    static_assert(std::is_nothrow_move_assignable_v<TypeParam>);
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(3);
    for (auto i = 0uz; i < 500; ++i)
    {
        auto const m = randomBytes(rng, (rng() % 1000) + 1);
        auto const cut = static_cast<std::size_t>(rng() % m.size());
        auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);

        TypeParam original;
        original(m.data(), cut);
        TypeParam constructed = std::move(original);
        constructed(m.data() + cut, m.size() - cut);
        ASSERT_EQ(hexDigest(constructed), expected);

        // The target of the assignment has its own message, which the assignment replaces.
        TypeParam source;
        source(m.data(), cut);
        TypeParam assigned;
        assigned(m.data(), m.size());
        assigned = std::move(source);
        assigned(m.data() + cut, m.size() - cut);
        ASSERT_EQ(hexDigest(assigned), expected);
    }
}

// The SHA-256 and SHA-512 hashers own an OpenSSL context, so they have no copy operations.
static_assert(!std::is_copy_constructible_v<Sha256Hasher>);
static_assert(!std::is_copy_assignable_v<Sha256Hasher>);
static_assert(!std::is_copy_constructible_v<Sha512Hasher>);
static_assert(!std::is_copy_assignable_v<Sha512Hasher>);

TEST(DigestCopyTest, ripemd160_copy_continues_the_message)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(6);
    for (auto i = 0uz; i < 500; ++i)
    {
        auto const m = randomBytes(rng, (rng() % 1000) + 1);
        auto const cut = static_cast<std::size_t>(rng() % m.size());
        Ripemd160Hasher original;
        original(m.data(), cut);
        Ripemd160Hasher copy = original;
        original(m.data() + cut, m.size() - cut);
        copy(m.data() + cut, m.size() - cut);
        auto const digest = hexDigest(original);
        ASSERT_EQ(digest, hexDigest(copy));
        ASSERT_EQ(digest, referenceDigest(HasherInfo<Ripemd160Hasher>::kName, m));
    }
}

TEST(DigestComposedTest, ripesha_is_ripemd160_of_sha256)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(4);
    auto const m = randomBytes(rng, 33);
    RipeshaHasher h;
    h(m.data(), m.size());
    Sha256Hasher s;
    s(m.data(), m.size());
    auto const sha = static_cast<Sha256Hasher::ResultType>(s);
    std::vector<std::uint8_t> const inner(sha.begin(), sha.end());
    EXPECT_EQ(hexDigest(h), referenceDigest(HasherInfo<Ripemd160Hasher>::kName, inner));
}

TEST(DigestComposedTest, sha512_half_is_the_first_half_of_sha512)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(5);
    auto const m = randomBytes(rng, 516);
    Sha512HalfHasher h;
    h(m.data(), m.size());
    auto const full = referenceDigest(HasherInfo<Sha512Hasher>::kName, m);
    EXPECT_EQ(hexDigest(h), full.substr(0, 64));
}

TEST(DigestComposedTest, secure_sha512_half_matches_sha512_half)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(7);
    auto const m = randomBytes(rng, 16);
    Sha512HalfHasher h;
    h(m.data(), m.size());
    Sha512HalfHasherS secure;
    secure(m.data(), m.size());
    EXPECT_EQ(
        static_cast<Sha512HalfHasherS::ResultType>(secure),
        static_cast<Sha512HalfHasher::ResultType>(h));
    EXPECT_EQ(sha512HalfS(m), sha512Half(m));
}

//------------------------------------------------------------------------------
// Reuse of the per-thread context.

template <class Hasher>
struct DigestCacheTest : ::testing::Test
{
};

using CachedHasherTypes = ::testing::Types<Sha256Hasher, Sha512Hasher>;
TYPED_TEST_SUITE(DigestCacheTest, CachedHasherTypes);

// A hasher that ends without a digest leaves a partial block in its context. The next hasher of
// the thread must not see it.
TYPED_TEST(DigestCacheTest, an_abandoned_hasher_does_not_change_the_next_digest)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(11);
    auto const secret = randomBytes(rng, 517);
    auto const m = randomBytes(rng, 33);
    auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);
    for (auto round = 0uz; round < 3; ++round)
    {
        {
            TypeParam abandoned;
            abandoned(secret.data(), secret.size());
        }
        EXPECT_EQ(hashWhole<TypeParam>(m), expected);
    }
}

// Hashers that live at the same time need their own contexts.
TYPED_TEST(DigestCacheTest, nested_hashers_are_independent)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(12);
    auto const a = randomBytes(rng, 200);
    auto const b = randomBytes(rng, 71);
    auto const c = randomBytes(rng, 5);
    for (auto round = 0uz; round < 3; ++round)
    {
        TypeParam outer;
        outer(a.data(), a.size());
        {
            TypeParam middle;
            middle(b.data(), b.size());
            TypeParam inner;
            inner(c.data(), c.size());
            EXPECT_EQ(
                boost::algorithm::to_lower_copy(strHex(static_cast<TypeParam::ResultType>(inner))),
                referenceDigest(HasherInfo<TypeParam>::kName, c));
            EXPECT_EQ(
                boost::algorithm::to_lower_copy(strHex(static_cast<TypeParam::ResultType>(middle))),
                referenceDigest(HasherInfo<TypeParam>::kName, b));
        }
        EXPECT_EQ(
            boost::algorithm::to_lower_copy(strHex(static_cast<TypeParam::ResultType>(outer))),
            referenceDigest(HasherInfo<TypeParam>::kName, a));
    }
}

// A hasher that is created in one thread and destroyed in another gives its context to the cache
// of the second thread.
TYPED_TEST(DigestCacheTest, a_hasher_can_end_in_another_thread)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(13);
    auto const m = randomBytes(rng, 100);
    auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);
    for (auto round = 0uz; round < 3; ++round)
    {
        auto hasher = std::make_unique<TypeParam>();
        (*hasher)(m.data(), 10);
        std::thread worker([&] {
            (*hasher)(m.data() + 10, m.size() - 10);
            EXPECT_EQ(
                boost::algorithm::to_lower_copy(
                    strHex(static_cast<TypeParam::ResultType>(*hasher))),
                expected);
            hasher.reset();
            EXPECT_EQ(hashWhole<TypeParam>(m), expected);
        });
        worker.join();
        EXPECT_EQ(hashWhole<TypeParam>(m), expected);
    }
}

// A thread that ends frees its cached context (a leak checker reports it otherwise).
TYPED_TEST(DigestCacheTest, many_short_threads)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(14);
    auto const m = randomBytes(rng, 64);
    auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);
    std::atomic<int> failures{0};
    for (auto round = 0uz; round < 50; ++round)
    {
        std::thread worker([&] {
            for (auto i = 0uz; i < 20; ++i)
            {
                if (hashWhole<TypeParam>(m) != expected)
                    ++failures;
            }
        });
        worker.join();
    }
    EXPECT_EQ(failures.load(), 0);
}

// Threads that run at the same time, with different messages, with nesting.
TYPED_TEST(DigestCacheTest, concurrent_threads)
{
    constexpr auto kThreads = 8uz;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (auto t = 0uz; t < kThreads; ++t)
    {
        workers.emplace_back([&failures, t] {
            // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
            std::mt19937_64 rng(100 + t);
            for (auto i = 0uz; i < 200; ++i)
            {
                auto const m = randomBytes(rng, rng() % 700);
                auto const other = randomBytes(rng, rng() % 100);
                auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);
                TypeParam h;
                h(m.data(), m.size());
                if (hashWhole<TypeParam>(other) !=
                    referenceDigest(HasherInfo<TypeParam>::kName, other))
                    ++failures;
                if (boost::algorithm::to_lower_copy(
                        strHex(static_cast<TypeParam::ResultType>(h))) != expected)
                    ++failures;
            }
        });
    }
    for (auto& worker : workers)
        worker.join();
    EXPECT_EQ(failures.load(), 0);
}

// A hasher that is moved from or to must not give a context to the cache twice.
TYPED_TEST(DigestCacheTest, moved_hashers_give_back_one_context)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(15);
    auto const m = randomBytes(rng, 90);
    auto const expected = referenceDigest(HasherInfo<TypeParam>::kName, m);
    for (auto round = 0uz; round < 3; ++round)
    {
        {
            TypeParam a;
            a(m.data(), 30);
            TypeParam b(std::move(a));
            TypeParam c;
            c = std::move(b);
            c(m.data() + 30, m.size() - 30);
            EXPECT_EQ(
                boost::algorithm::to_lower_copy(strHex(static_cast<TypeParam::ResultType>(c))),
                expected);
        }
        // Two hashers that live at the same time must not share a context after the moves.
        TypeParam x;
        TypeParam y;
        x(m.data(), m.size());
        y(m.data(), 1);
        EXPECT_EQ(
            boost::algorithm::to_lower_copy(strHex(static_cast<TypeParam::ResultType>(x))),
            expected);
    }
}

namespace {

/**
 * @brief A thread-local object that hashes when the thread ends.
 */
struct HashAtThreadExit
{
    std::vector<std::uint8_t> const* message;
    std::string const* expected;
    std::atomic<int>* failures;

    /**
     * @brief Hash the message. The caches of the thread may already be closed.
     */
    ~HashAtThreadExit()
    {
        if (hashWhole<Sha256Hasher>(*message) != *expected)
            ++*failures;
    }
};

}  // namespace

// A hasher that ends after the cache of its thread closed frees its context.
TEST(DigestCacheTest, hashing_while_the_thread_exits)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(16);
    auto const m = randomBytes(rng, 40);
    auto const expected = referenceDigest("SHA256", m);
    std::atomic<int> failures{0};
    std::thread worker([&] {
        // The object is created before the first hasher, so the cache closes first.
        thread_local HashAtThreadExit const kExitHasher{
            .message = &m,
            .expected = &expected,
            .failures = &failures,
        };
        static_cast<void>(&kExitHasher);
        if (hashWhole<Sha256Hasher>(m) != expected)
            ++failures;
    });
    worker.join();
    EXPECT_EQ(failures.load(), 0);
}

// A secure hasher gives the same digest as the plain one, also when a plain hasher ran before it
// and left a context in the cache, and the secure hasher does not use that context.
TEST(DigestCacheTest, secure_hasher_after_plain_hasher)
{
    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937_64 rng(17);
    auto const m = randomBytes(rng, 300);
    auto const expected = referenceDigest("SHA512", m).substr(0, 64);
    for (auto round = 0uz; round < 3; ++round)
    {
        {
            Sha512Hasher plain;
            plain(m.data(), 17);
        }
        Sha512HalfHasherS secure;
        secure(m.data(), m.size());
        EXPECT_EQ(
            boost::algorithm::to_lower_copy(
                strHex(static_cast<Sha512HalfHasherS::ResultType>(secure))),
            expected);
        // The plain hasher that follows takes the cached context, not the one of the secure hasher.
        EXPECT_EQ(hashWhole<Sha512Hasher>(m), referenceDigest("SHA512", m));
    }
}
