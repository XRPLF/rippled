#include <xrpl/basics/TaggedCache.h>

#include <xrpl/basics/IntrusivePointer.h>
#include <xrpl/basics/IntrusiveRefCounts.h>
#include <xrpl/basics/TaggedCache.ipp>  // IWYU pragma: keep
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/Protocol.h>

#include <gtest/gtest.h>
#include <helpers/TestSink.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace xrpl {

struct TaggedCacheTestBase : public ::testing::Test
{
    using Key = LedgerIndex;

    // A single `++clock` plus a sweep is enough to age any entry out.
    static constexpr std::chrono::seconds kExpiration{1};
    static constexpr int kTargetSize = 1;

    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;  ///< ManualClock starts at zero
};

struct TaggedCacheTest : public TaggedCacheTestBase
{
    using Value = std::string;
    using Cache = TaggedCache<Key, Value>;

    Cache cache{"test", kTargetSize, kExpiration, clock, journal};
};

TEST_F(TaggedCacheTest, insert_then_retrieve)
{
    EXPECT_EQ(cache.getCacheSize(), 0);
    EXPECT_EQ(cache.getTrackSize(), 0);

    EXPECT_FALSE(cache.insert(1, "one"));
    EXPECT_EQ(cache.getCacheSize(), 1);
    EXPECT_EQ(cache.getTrackSize(), 1);

    std::string retrieved;
    EXPECT_TRUE(cache.retrieve(1, retrieved));
    EXPECT_EQ(retrieved, "one");
}

TEST_F(TaggedCacheTest, sweep_purges_an_aged_entry)
{
    EXPECT_FALSE(cache.insert(1, "one"));

    ++clock;
    cache.sweep();

    EXPECT_EQ(cache.getCacheSize(), 0);
    EXPECT_EQ(cache.getTrackSize(), 0);
}

TEST_F(TaggedCacheTest, sweep_keeps_tracking_an_entry_a_caller_still_holds)
{
    EXPECT_FALSE(cache.insert(2, "two"));
    EXPECT_EQ(cache.getCacheSize(), 1);
    EXPECT_EQ(cache.getTrackSize(), 1);

    {
        // Scope is load-bearing: the entry survives the sweep only while this
        // pointer is alive.
        auto const held = cache.fetch(2);
        EXPECT_NE(held, nullptr);

        ++clock;
        cache.sweep();
        EXPECT_EQ(cache.getCacheSize(), 0);
        EXPECT_EQ(cache.getTrackSize(), 1);
    }

    ++clock;
    cache.sweep();
    EXPECT_EQ(cache.getCacheSize(), 0);
    EXPECT_EQ(cache.getTrackSize(), 0);
}

TEST_F(TaggedCacheTest, canonicalize_replace_client_hands_back_the_cached_object)
{
    EXPECT_FALSE(cache.insert(3, "three"));

    {
        // Scope is load-bearing: both pointers must die before the sweep below.
        auto const cached = cache.fetch(3);
        auto candidate = std::make_shared<Value>("three");
        cache.canonicalizeReplaceClient(3, candidate);

        EXPECT_EQ(cached.get(), candidate.get());
    }

    // Canonicalizing left no lingering reference, so the entry still ages out.
    ++clock;
    cache.sweep();
    EXPECT_EQ(cache.getCacheSize(), 0);
    EXPECT_EQ(cache.getTrackSize(), 0);
}

TEST_F(TaggedCacheTest, canonicalize_replace_client_revives_a_swept_entry)
{
    EXPECT_FALSE(cache.insert(4, "four"));
    EXPECT_EQ(cache.getCacheSize(), 1);
    EXPECT_EQ(cache.getTrackSize(), 1);

    {
        // Scope is load-bearing: the final sweep must see nothing held.
        auto const held = cache.fetch(4);
        EXPECT_NE(held, nullptr);
        // Fetching does not disturb the counts.
        EXPECT_EQ(cache.getCacheSize(), 1);
        EXPECT_EQ(cache.getTrackSize(), 1);

        ++clock;
        cache.sweep();
        EXPECT_EQ(cache.getCacheSize(), 0);
        EXPECT_EQ(cache.getTrackSize(), 1);

        auto candidate = std::make_shared<Value>("four");
        EXPECT_TRUE(cache.canonicalizeReplaceClient(4, candidate));
        EXPECT_EQ(cache.getCacheSize(), 1);
        EXPECT_EQ(cache.getTrackSize(), 1);

        EXPECT_EQ(held.get(), candidate.get());
    }

    ++clock;
    cache.sweep();
    EXPECT_EQ(cache.getCacheSize(), 0);
    EXPECT_EQ(cache.getTrackSize(), 0);
}

TEST_F(TaggedCacheTest, canonicalize_replace_cache_installs_the_new_object)
{
    EXPECT_FALSE(cache.insert(5, "five"));
    EXPECT_EQ(cache.getCacheSize(), 1);
    EXPECT_EQ(cache.size(), 1);

    {
        // Scope is load-bearing: the final sweep must see nothing held.
        auto const held = cache.fetch(5);
        EXPECT_NE(held, nullptr);
        // Fetching does not disturb the counts.
        EXPECT_EQ(cache.getCacheSize(), 1);
        EXPECT_EQ(cache.size(), 1);

        ++clock;
        cache.sweep();
        EXPECT_EQ(cache.getCacheSize(), 0);
        EXPECT_EQ(cache.size(), 1);

        auto const replacement = std::make_shared<Value>("five_2");
        EXPECT_TRUE(cache.canonicalizeReplaceCache(5, replacement));
        EXPECT_EQ(cache.getCacheSize(), 1);
        EXPECT_EQ(cache.size(), 1);

        // Unlike ReplaceClient, the caller's object wins and the old one is
        // left untouched in the caller's hands.
        EXPECT_NE(held.get(), replacement.get());
        EXPECT_EQ(*replacement, "five_2");

        auto const refetched = cache.fetch(5);
        EXPECT_NE(refetched, nullptr);
        EXPECT_EQ(refetched.get(), replacement.get());
        EXPECT_NE(refetched.get(), held.get());
    }

    ++clock;
    cache.sweep();
    EXPECT_EQ(cache.getCacheSize(), 0);
    EXPECT_EQ(cache.size(), 0);
}

namespace {

struct TestRefCountObject : IntrusiveRefCounts
{
    std::string data;

    // Needed to support weak intrusive pointers
    virtual void
    partialDestructor()
    {
    }

    TestRefCountObject() = default;
    explicit TestRefCountObject(std::string data) : data(std::move(data))
    {
    }

    bool
    operator==(std::string const& other) const
    {
        return data == other;
    }
};

}  // namespace

struct IntrusiveTaggedCacheTest : public TaggedCacheTestBase
{
    using IntrPtrCache = TaggedCache<
        Key,
        TestRefCountObject,
        /*IsKeyCache*/ false,
        intr_ptr::SharedWeakUnionPtr<TestRefCountObject>,
        intr_ptr::SharedPtr<TestRefCountObject>>;

    IntrPtrCache intrPtrCache{"IntrPtrTest", kTargetSize, kExpiration, clock, journal};
};

TEST_F(IntrusiveTaggedCacheTest, canonicalize_replace_cache_replaces_the_entry)
{
    intrPtrCache.canonicalizeReplaceCache(1, intr_ptr::makeShared<TestRefCountObject>("one"));
    EXPECT_EQ(intrPtrCache.getCacheSize(), 1);
    EXPECT_EQ(intrPtrCache.size(), 1);

    intrPtrCache.canonicalizeReplaceCache(
        1, intr_ptr::makeShared<TestRefCountObject>("one_replaced"));
    EXPECT_EQ(*intrPtrCache.fetch(1), "one_replaced");
}

TEST_F(IntrusiveTaggedCacheTest, canonicalize_replace_cache_replaces_a_swept_entry)
{
    intrPtrCache.canonicalizeReplaceCache(1, intr_ptr::makeShared<TestRefCountObject>("one"));

    // Load-bearing: without this the sweep drops the entry and size() is 0.
    auto const held = intrPtrCache.fetch(1);

    ++clock;
    intrPtrCache.sweep();
    EXPECT_EQ(intrPtrCache.getCacheSize(), 0);
    EXPECT_EQ(intrPtrCache.size(), 1);

    intrPtrCache.canonicalizeReplaceCache(
        1, intr_ptr::makeShared<TestRefCountObject>("one_replaced_2"));
    EXPECT_EQ(*intrPtrCache.fetch(1), "one_replaced_2");
}

TEST_F(IntrusiveTaggedCacheTest, an_entry_can_be_reinserted_after_del)
{
    intrPtrCache.canonicalizeReplaceCache(1, intr_ptr::makeShared<TestRefCountObject>("one"));

    // Nothing else holds the entry, so del() drops it from the map too.
    EXPECT_TRUE(intrPtrCache.del(1, true));
    EXPECT_EQ(intrPtrCache.getCacheSize(), 0);
    EXPECT_EQ(intrPtrCache.size(), 0);

    intrPtrCache.canonicalizeReplaceCache(
        1, intr_ptr::makeShared<TestRefCountObject>("one_replaced_3"));
    EXPECT_EQ(*intrPtrCache.fetch(1), "one_replaced_3");
}

TEST_F(IntrusiveTaggedCacheTest, an_expired_weak_entry_is_replaced_after_del)
{
    intrPtrCache.canonicalizeReplaceCache(1, intr_ptr::makeShared<TestRefCountObject>("one"));
    {
        // While held, del() only demotes the entry to a weak pointer, so it
        // stays in the map and expires once this scope releases it.
        auto const held = intrPtrCache.fetch(1);
        EXPECT_TRUE(intrPtrCache.del(1, true));
        EXPECT_EQ(intrPtrCache.getCacheSize(), 0);
        EXPECT_EQ(intrPtrCache.size(), 1);
    }

    EXPECT_FALSE(intrPtrCache.canonicalizeReplaceCache(
        1, intr_ptr::makeShared<TestRefCountObject>("one_replaced")));
    EXPECT_EQ(intrPtrCache.getCacheSize(), 1);
    EXPECT_EQ(intrPtrCache.size(), 1);
    EXPECT_EQ(*intrPtrCache.fetch(1), "one_replaced");
}

TEST_F(IntrusiveTaggedCacheTest, sweep_empties_the_cache_once_nothing_is_held)
{
    intrPtrCache.canonicalizeReplaceCache(1, intr_ptr::makeShared<TestRefCountObject>("one"));

    ++clock;
    intrPtrCache.sweep();
    EXPECT_EQ(intrPtrCache.getCacheSize(), 0);
    EXPECT_EQ(intrPtrCache.size(), 0);
}

TEST_F(TaggedCacheTest, fetch_and_modify_revives_a_swept_entry)
{
    cache.fetchAndModify(1, [](std::string& v) { v = "one"; });
    auto const held = cache.fetch(1);
    ASSERT_NE(held, nullptr);

    ++clock;
    cache.sweep();
    EXPECT_EQ(cache.getCacheSize(), 0);  // demoted to weak
    EXPECT_EQ(cache.getTrackSize(), 1);  // still tracked while `held` is alive

    cache.fetchAndModify(1, [](std::string& v) { v += "_modified"; });
    EXPECT_EQ(*held, "one_modified");    // the same object was mutated
    EXPECT_EQ(cache.getCacheSize(), 1);  // and promoted back to strong
    EXPECT_EQ(cache.getTrackSize(), 1);
    EXPECT_EQ(cache.fetch(1).get(), held.get());
}

TEST_F(TaggedCacheTest, fetch_and_modify_replaces_an_expired_entry)
{
    cache.fetchAndModify(1, [](std::string& v) { v = "one"; });
    {
        auto const held = cache.fetch(1);
        ASSERT_NE(held, nullptr);
        ++clock;
        cache.sweep();
        EXPECT_EQ(cache.getCacheSize(), 0);
        EXPECT_EQ(cache.getTrackSize(), 1);
    }
    // The weak entry is now expired but has not been erased by a sweep yet.
    std::string observed = "unset";
    cache.fetchAndModify(1, [&observed](std::string& v) {
        observed = v;
        v = "two";
    });
    EXPECT_EQ(observed, "");  // a fresh, default-constructed object
    EXPECT_EQ(cache.getCacheSize(), 1);
    EXPECT_EQ(cache.getTrackSize(), 1);
    EXPECT_EQ(*cache.fetch(1), "two");
}

// Returns the keys 1..count, which is what getKeys() should hold, once sorted,
// after those keys were inserted.
static std::vector<LedgerIndex>
keysUpTo(LedgerIndex count)
{
    std::vector<LedgerIndex> keys(count);
    std::ranges::iota(keys, LedgerIndex{1});
    return keys;
}

TEST_F(TaggedCacheTest, get_keys_returns_every_key_once)
{
    constexpr LedgerIndex kCount = 1'000;
    for (LedgerIndex key = 1; key <= kCount; ++key)
        cache.insert(key, "value");

    auto keys = cache.getKeys();
    std::ranges::sort(keys);
    EXPECT_EQ(keys, keysUpTo(kCount));
}

TEST_F(TaggedCacheTest, get_keys_returns_every_key_once_from_a_large_cache)
{
    // Large enough that getKeys() copies the partitions on separate threads.
    constexpr LedgerIndex kCount = 250'000;
    for (LedgerIndex key = 1; key <= kCount; ++key)
        cache.insert(key, "value");

    auto keys = cache.getKeys();
    std::ranges::sort(keys);
    EXPECT_EQ(keys, keysUpTo(kCount));
}

TEST_F(TaggedCacheTest, get_keys_of_an_empty_cache_is_empty)
{
    EXPECT_TRUE(cache.getKeys().empty());
}

TEST_F(IntrusiveTaggedCacheTest, fetch_and_modify_supports_intrusive_pointers)
{
    // Miss: the placeholder is built with intr_ptr::makeShared and installed.
    intrPtrCache.fetchAndModify(1, [](TestRefCountObject& v) { v.data = "one"; });
    EXPECT_EQ(intrPtrCache.getCacheSize(), 1);
    EXPECT_EQ(intrPtrCache.getTrackSize(), 1);

    auto const held = intrPtrCache.fetch(1);
    ASSERT_NE(held, nullptr);
    EXPECT_EQ(*held, "one");

    // Hit: the cached object is mutated in place, no new entry.
    intrPtrCache.fetchAndModify(1, [](TestRefCountObject& v) { v.data += "_modified"; });
    EXPECT_EQ(*held, "one_modified");
    EXPECT_EQ(intrPtrCache.getCacheSize(), 1);
    EXPECT_EQ(intrPtrCache.fetch(1).get(), held.get());
}

TEST_F(TaggedCacheTest, fetch_and_modify)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};

    TestStopwatch clock;
    clock.set(0);

    struct MutableValue
    {
        int counter = 0;
        std::string name;
    };

    using Key = LedgerIndex;
    using MutCache = TaggedCache<Key, MutableValue>;

    MutCache mc("mutable_test", 2, 2s, clock, journal);

    // A. Insert on miss: fetchAndModify creates entry and mutates it.
    mc.fetchAndModify(5, [](MutableValue& v) {
        v.counter = 42;
        v.name = "initial";
    });

    EXPECT_EQ(mc.getCacheSize(), 1);
    EXPECT_EQ(mc.getTrackSize(), 1);

    // Verify the mutation persisted.
    auto const p1 = mc.fetch(5);
    ASSERT_NE(p1, nullptr);
    EXPECT_EQ(p1->counter, 42);
    EXPECT_EQ(p1->name, "initial");

    // Keep a second strong pointer to verify in-place modification.
    auto const p2 = mc.fetch(5);
    ASSERT_NE(p2, nullptr);
    EXPECT_EQ(p1.get(), p2.get());  // Same object

    // B. Modify existing object on hit.
    mc.fetchAndModify(5, [](MutableValue& v) {
        v.counter += 10;
        v.name = "modified";
    });

    // No new entry was created.
    EXPECT_EQ(mc.getCacheSize(), 1);
    EXPECT_EQ(mc.getTrackSize(), 1);

    // The same object was mutated (both strong pointers see the change).
    EXPECT_EQ(p1->counter, 52);
    EXPECT_EQ(p1->name, "modified");
    EXPECT_EQ(p2->counter, 52);

    // Fresh fetch returns the same object identity.
    auto const p3 = mc.fetch(5);
    ASSERT_NE(p3, nullptr);
    EXPECT_EQ(p3.get(), p1.get());
    EXPECT_EQ(p3->counter, 52);
}

TEST(TaggedCacheLockHoldTest, lock_hold_peak_records_getkeys_and_sweep_then_resets)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;
    clock.set(0);

    using Cache = TaggedCache<LedgerIndex, std::string>;
    Cache c("peak", 0, 1s, clock, journal);

    // Nothing has held the lock yet.
    EXPECT_EQ(c.takeLockHoldPeak(), 0ns);

    // Enough entries that copying every key takes a measurable time.
    for (LedgerIndex i = 0; i < 200'000; ++i)
        c.insert(i, "v");

    auto const keys = c.getKeys();
    ASSERT_EQ(keys.size(), 200'000u);
    auto const afterGetKeys = c.takeLockHoldPeak();
    EXPECT_GT(afterGetKeys, 0ns);
    // take() is destructive: the next read starts from zero.
    EXPECT_EQ(c.takeLockHoldPeak(), 0ns);

    // A sweep that expires everything also holds the lock over every entry.
    ++clock;
    ++clock;
    c.sweep();
    EXPECT_GT(c.takeLockHoldPeak(), 0ns);
    EXPECT_EQ(c.getTrackSize(), 0);
}

TEST(TaggedCachePartitionTest, for_each_key_partition_visits_every_key_exactly_once)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;
    clock.set(0);

    using Cache = TaggedCache<LedgerIndex, std::string>;
    Cache c("partitions", 0, 1s, clock, journal);

    constexpr LedgerIndex keyCount = 10'000;
    for (LedgerIndex i = 0; i < keyCount; ++i)
        c.insert(i, "v");
    ASSERT_EQ(c.getTrackSize(), static_cast<int>(keyCount));

    std::vector<LedgerIndex> visited;
    std::size_t calls = 0;
    c.forEachKeyPartition([&](std::vector<LedgerIndex> const& keys) {
        ++calls;
        visited.insert(visited.end(), keys.begin(), keys.end());
    });

    // The cache's map is built with one partition per hardware thread, and the
    // callback runs once per partition.
    EXPECT_EQ(calls, static_cast<std::size_t>(std::thread::hardware_concurrency()));

    auto expected = c.getKeys();
    std::ranges::sort(expected);
    std::ranges::sort(visited);
    ASSERT_EQ(visited.size(), keyCount);
    EXPECT_EQ(visited, expected);
}

TEST(TaggedCachePartitionTest, for_each_key_partition_on_empty_cache_calls_back_with_empty_batches)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;
    clock.set(0);

    using Cache = TaggedCache<LedgerIndex, std::string>;
    Cache const c("empty", 0, 1s, clock, journal);

    std::size_t calls = 0;
    std::size_t keysSeen = 0;
    c.forEachKeyPartition([&](std::vector<LedgerIndex> const& keys) {
        ++calls;
        keysSeen += keys.size();
    });

    EXPECT_EQ(calls, static_cast<std::size_t>(std::thread::hardware_concurrency()));
    EXPECT_EQ(keysSeen, 0u);
}

TEST(TaggedCachePartitionTest, for_each_key_partition_releases_the_mutex_while_the_callback_runs)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;
    clock.set(0);

    using Cache = TaggedCache<LedgerIndex, std::string>;
    Cache c("unlocked", 0, 1s, clock, journal);
    constexpr LedgerIndex keyCount = 1'000;
    for (LedgerIndex i = 0; i < keyCount; ++i)
        c.insert(i, "v");

    // getTrackSize() takes the cache mutex. The mutex is recursive, so the
    // probe must run on another thread. If this thread held the mutex during
    // the callback, the probe would block, and wait_for would time out.
    static constexpr auto kProbeBound = 1s;

    // Kept outside the callback: a std::async future blocks in its destructor,
    // so destroying it while the mutex is held would deadlock.
    std::vector<std::future<int>> probes;
    std::size_t calls = 0;
    std::size_t unlockedDuringCallback = 0;
    bool timedOut = false;
    c.forEachKeyPartition([&](std::vector<LedgerIndex> const&) {
        ++calls;
        // After one timeout the answer is known, so stop paying the bound.
        if (timedOut)
            return;
        auto& probe =
            probes.emplace_back(std::async(std::launch::async, [&c] { return c.getTrackSize(); }));
        if (probe.wait_for(kProbeBound) != std::future_status::ready)
        {
            timedOut = true;
            return;
        }
        // The probe really ran under the mutex and saw the whole cache.
        EXPECT_EQ(probe.get(), static_cast<int>(keyCount));
        ++unlockedDuringCallback;
    });

    EXPECT_EQ(calls, static_cast<std::size_t>(std::thread::hardware_concurrency()));
    EXPECT_FALSE(timedOut);
    EXPECT_EQ(unlockedDuringCallback, calls);
}

TEST(TaggedCachePartitionTest, for_each_key_partition_tolerates_inserts_from_another_thread)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;
    clock.set(0);

    using Cache = TaggedCache<LedgerIndex, std::string>;
    Cache c("concurrent", 0, 1s, clock, journal);

    constexpr LedgerIndex original = 5'000;
    for (LedgerIndex i = 0; i < original; ++i)
        c.insert(i, "v");

    // While one partition's keys are being handled, another thread inserts a
    // fresh key. The mutex is free during the callback, so the insert must
    // complete (a held mutex would deadlock the join), and every original key
    // must still be visited exactly once. Whether the new keys are visited
    // depends on which partition they land in, so only their count is bounded.
    std::vector<LedgerIndex> visited;
    LedgerIndex next = original;
    c.forEachKeyPartition([&](std::vector<LedgerIndex> const& keys) {
        visited.insert(visited.end(), keys.begin(), keys.end());
        std::thread inserter([&] { c.insert(next, "late"); });
        inserter.join();
        ++next;
    });

    std::ranges::sort(visited);
    EXPECT_EQ(std::ranges::adjacent_find(visited), visited.end());
    auto const originals =
        std::ranges::count_if(visited, [](LedgerIndex k) { return k < original; });
    EXPECT_EQ(static_cast<LedgerIndex>(originals), original);
    EXPECT_LE(visited.size() - static_cast<std::size_t>(originals), next - original);
    EXPECT_EQ(c.getTrackSize(), static_cast<int>(next));
}

TEST(TaggedCachePartitionTest, for_each_key_partition_records_a_lock_hold_peak)
{
    using namespace std::chrono_literals;
    beast::Journal const journal{TestSink::instance()};
    TestStopwatch clock;
    clock.set(0);

    using Cache = TaggedCache<LedgerIndex, std::string>;
    Cache c("peak-by-partition", 0, 1s, clock, journal);
    for (LedgerIndex i = 0; i < 200'000; ++i)
        c.insert(i, "v");
    EXPECT_EQ(c.takeLockHoldPeak(), 0ns);

    c.forEachKeyPartition([](std::vector<LedgerIndex> const&) {});

    // Each partition copy is one hold; the peak is the longest of them.
    EXPECT_GT(c.takeLockHoldPeak(), 0ns);
    EXPECT_EQ(c.takeLockHoldPeak(), 0ns);
}

}  // namespace xrpl
