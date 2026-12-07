#include <test/jtx/Env.h>

#include <xrpld/app/ledger/OpenLedger.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ApplyViewImpl.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <random>
#include <set>
#include <thread>
#include <vector>

namespace xrpl::test {

// Randomized differential test of succ() through stacked views with the
// erased-run memo in ApplyStateTable and RawStateTable. Every layer's answer
// is compared with a plain std::set model of the keys live at that layer, for
// random keys and random `last` bounds, across random erase/insert/commit/
// discard sequences. Any memo entry that goes stale shows up as a mismatch.
class SuccMemo_test : public beast::unit_test::Suite
{
    using key_type = ReadView::key_type;
    using Model = std::set<key_type>;

    static Keylet
    k(std::uint64_t id)
    {
        return Keylet{ltACCOUNT_ROOT, UInt256(id)};
    }

    static SLE::pointer
    sle(std::uint64_t id)
    {
        auto const le = std::make_shared<SLE>(k(id));
        le->setFieldU32(sfSequence, 1);
        return le;
    }

    static void
    wipe(OpenLedger& openLedger)
    {
        openLedger.modify([](OpenView& view, beast::Journal) {
            std::optional<UInt256> next;
            next.emplace(0);
            for (;;)
            {
                next = view.succ(*next);
                if (!next)
                    break;
                view.rawErase(std::make_shared<SLE>(*view.read(keylet::unchecked(*next))));
            }
            return true;
        });
    }

    static std::optional<key_type>
    refSucc(Model const& m, key_type const& key, std::optional<key_type> const& last)
    {
        auto const it = m.upper_bound(key);
        if (it == m.end())
            return std::nullopt;
        if (last && *it >= *last)
            return std::nullopt;
        return *it;
    }

    template <class Rng>
    static key_type
    randomKey(Rng& rng, std::uint64_t universe)
    {
        // Mostly keys in or just around the universe, sometimes anywhere.
        // NOLINTNEXTLINE(misc-const-correctness)
        std::uniform_int_distribution<int> kind(0, 9);
        if (kind(rng) < 8)
        {
            // NOLINTNEXTLINE(misc-const-correctness)
            std::uniform_int_distribution<std::uint64_t> id(0, universe + 1);
            return UInt256(id(rng));
        }
        key_type x;
        // NOLINTNEXTLINE(misc-const-correctness)
        std::uniform_int_distribution<int> byte(0, 255);
        for (auto& b : x)
            b = static_cast<std::uint8_t>(byte(rng));
        return x;
    }

    // Compare one view against its model for a batch of random queries.
    template <class Rng>
    std::size_t
    check(ReadView const& v, Model const& m, Rng& rng, std::uint64_t universe)
    {
        std::size_t mismatches = 0;
        // NOLINTNEXTLINE(misc-const-correctness)
        std::uniform_int_distribution<int> coin(0, 2);
        for (std::uint64_t id = 0; id <= universe + 1; ++id)
        {
            std::optional<key_type> last;
            if (coin(rng) == 0)
                last = randomKey(rng, universe);
            key_type const key = UInt256(id);
            if (v.succ(key, last) != refSucc(m, key, last))
                ++mismatches;
        }
        for (int i = 0; i < 16; ++i)
        {
            auto const key = randomKey(rng, universe);
            std::optional<key_type> last;
            if (coin(rng) == 0)
                last = randomKey(rng, universe);
            if (v.succ(key, last) != refSucc(m, key, last))
                ++mismatches;
        }
        return mismatches;
    }

    template <class Rng>
    static std::optional<key_type>
    pick(Model const& m, Rng& rng)
    {
        if (m.empty())
            return std::nullopt;
        // NOLINTNEXTLINE(misc-const-correctness)
        std::uniform_int_distribution<std::size_t> idx(0, m.size() - 1);
        auto it = m.begin();
        std::advance(it, idx(rng));
        return *it;
    }

    void
    runSeed(std::uint64_t seed)
    {
        using namespace jtx;
        Env env(*this);
        wipe(env.app().getOpenLedger());
        auto const open = env.current();

        std::mt19937_64 rng(seed);
        std::uint64_t const universe = 48;
        std::uniform_int_distribution<int> coin(0, 1);

        // Layer 0: the immutable base. Random subset of 1..universe live.
        ApplyViewImpl base(&*open, TapNone);
        Model model0;
        for (std::uint64_t id = 1; id <= universe; ++id)
        {
            if (coin(rng) != 0)
            {
                base.rawInsert(sle(id));
                model0.insert(k(id).key);
            }
        }
        Model universeKeys;
        for (std::uint64_t id = 1; id <= universe; ++id)
            universeKeys.insert(k(id).key);

        std::size_t mismatches = 0;

        // Layer 1: OpenView over the base (RawStateTable memo).
        OpenView ov(&base);
        Model model1 = model0;

        for (int ledger = 0; ledger < 4; ++ledger)
        {
            // Direct edits to the open view while nothing is stacked on it.
            for (int i = 0; i < 4; ++i)
            {
                if (coin(rng) != 0)
                {
                    if (auto const key = pick(model1, rng))
                    {
                        ov.rawErase(std::make_shared<SLE>(*ov.read(keylet::unchecked(*key))));
                        model1.erase(*key);
                    }
                }
                else
                {
                    Model dead;
                    for (auto const& key : universeKeys)
                    {
                        if (!model1.contains(key))
                            dead.insert(key);
                    }
                    if (auto const key = pick(dead, rng))
                    {
                        ov.rawInsert(std::make_shared<SLE>(Keylet{ltACCOUNT_ROOT, *key}));
                        model1.insert(*key);
                    }
                }
            }
            mismatches += check(ov, model1, rng, universe);

            // Layer 2: a transaction-level sandbox (ApplyStateTable memo).
            Sandbox s1(&ov, TapNone);
            Model model2 = model1;

            for (int tx = 0; tx < 6; ++tx)
            {
                // Layer 3: a nested sandbox, as flow() stacks on its outer one.
                Sandbox s2(&s1);
                Model model3 = model2;

                for (int op = 0; op < 6; ++op)
                {
                    if (coin(rng) != 0)
                    {
                        if (auto const key = pick(model3, rng))
                        {
                            auto const le = s2.peek(keylet::unchecked(*key));
                            if (BEAST_EXPECT(le))
                            {
                                s2.erase(le);
                                model3.erase(*key);
                            }
                        }
                    }
                    else
                    {
                        Model dead;
                        for (auto const& key : universeKeys)
                        {
                            if (!model3.contains(key))
                                dead.insert(key);
                        }
                        if (auto const key = pick(dead, rng))
                        {
                            s2.insert(std::make_shared<SLE>(Keylet{ltACCOUNT_ROOT, *key}));
                            model3.insert(*key);
                        }
                    }
                    mismatches += check(s2, model3, rng, universe);
                }
                mismatches += check(s1, model2, rng, universe);
                mismatches += check(ov, model1, rng, universe);

                if (coin(rng) != 0)
                {
                    s2.apply(s1);
                    model2 = model3;
                }
                mismatches += check(s1, model2, rng, universe);
            }

            if (coin(rng) != 0)
            {
                s1.apply(ov);
                model1 = model2;
            }
            mismatches += check(ov, model1, rng, universe);
        }

        if (!BEAST_EXPECT(mismatches == 0))
            log << "seed " << seed << ": " << mismatches << " succ mismatches" << std::endl;
    }

    void
    testRandomizedStacks()
    {
        testcase("Randomized stacked succ against model");
        for (std::uint64_t seed = 1; seed <= 6; ++seed)
            runSeed(seed);
    }

    // Many threads reading succ() on one published OpenView while copies are
    // taken, as RPC readers and OpenLedger::modify do. Every answer must match
    // the model; the memo is written concurrently under its mutex.
    void
    testConcurrentReaders()
    {
        testcase("Concurrent readers on a published OpenView");

        using namespace jtx;
        Env env(*this);
        wipe(env.app().getOpenLedger());
        auto const open = env.current();

        std::uint64_t const universe = 200;
        ApplyViewImpl base(&*open, TapNone);
        for (std::uint64_t id = 1; id <= universe; ++id)
            base.rawInsert(sle(id));

        OpenView ov(&base);
        Model model;
        for (std::uint64_t id = 1; id <= universe; ++id)
        {
            // Leave every tenth key live so there are long erased runs.
            if (id % 10 == 0 || id == 1)
            {
                model.insert(k(id).key);
            }
            else
            {
                ov.rawErase(sle(id));
            }
        }
        OpenView const& published = ov;

        std::atomic<std::size_t> mismatches{0};
        auto const reader = [&](std::uint64_t seed) {
            std::mt19937_64 rng(seed);
            std::uniform_int_distribution<std::uint64_t> id(0, universe + 1);
            std::uniform_int_distribution<int> coin(0, 2);
            for (int i = 0; i < 2000; ++i)
            {
                key_type const key = UInt256(id(rng));
                std::optional<key_type> last;
                if (coin(rng) == 0)
                    last = UInt256(id(rng));
                if (published.succ(key, last) != refSucc(model, key, last))
                    ++mismatches;
            }
        };

        std::vector<std::thread> threads;
        for (std::uint64_t t = 1; t <= 4; ++t)
            threads.emplace_back(reader, t);

        // Meanwhile take copies, as OpenLedger::modify does, and check them.
        // NOLINTNEXTLINE(bugprone-random-generator-seed)
        std::mt19937_64 rng(99);
        // NOLINTNEXTLINE(misc-const-correctness)
        std::uniform_int_distribution<std::uint64_t> id(0, universe + 1);
        for (int i = 0; i < 10; ++i)
        {
            OpenView const copy(published);
            for (int q = 0; q < 50; ++q)
            {
                key_type const key = UInt256(id(rng));
                if (copy.succ(key) != refSucc(model, key, std::nullopt))
                    ++mismatches;
            }
        }
        for (auto& t : threads)
            t.join();

        BEAST_EXPECT(mismatches == 0);
    }

    void
    run() override
    {
        testRandomizedStacks();
        testConcurrentReaders();
    }
};

BEAST_DEFINE_TESTSUITE(SuccMemo, ledger, xrpl);

}  // namespace xrpl::test
