#include <test/app/AcquireTestHelpers.h>
#include <test/app/ThrowingNodeStore.h>
#include <test/jtx/CheckMessageLogs.h>
#include <test/jtx/Env.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/jss.h>

#include <functional>
#include <memory>

namespace xrpl::test {

struct LedgerCleaner_test : public beast::unit_test::Suite
{
    /**
     * @brief Ask the cleaner, through its admin command, to check one ledger in full.
     *
     * @param env The environment to run in.
     * @param seq The ledger to clean.
     */
    void
    clean(jtx::Env& env, LedgerIndex seq)
    {
        json::Value params;
        params[jss::ledger] = seq;
        auto const reply = env.rpc("json", "ledger_cleaner", to_string(params));
        BEAST_EXPECT(reply[jss::result][jss::status] == "success");
    }

    /**
     * @brief Get the cleaner's report on itself, as the print admin command gives it.
     *
     * @param env The environment to run in.
     * @return The report.
     */
    static json::Value
    report(jtx::Env& env)
    {
        return env.rpc("print", "ledgercleaner")[jss::result]["ledgercleaner"];
    }

    /**
     * @brief Wait for the pass in progress to end.
     *
     * clean() records the range before it returns, so the report says "running" from then until
     * the pass ends.
     *
     * @param env The environment to run in.
     * @return Whether the cleaner went idle in time.
     */
    static bool
    waitForIdle(jtx::Env& env)
    {
        return waitFor([&env] { return report(env)[jss::status] == "idle"; });
    }

    /**
     * @brief Run one pass, and wait for it to end.
     *
     * @param env The environment to run in.
     * @param seq The ledger to clean.
     * @param stopped Set to false before the pass starts. The log manager of the environment sets
     * it to true when the pass is abandoned by an exception handler.
     * @return Whether the cleaner went idle in time.
     */
    bool
    cleanAndWait(jtx::Env& env, LedgerIndex seq, bool& stopped)
    {
        // The cleaner thread is idle here, so it does not write the flag.
        stopped = false;
        clean(env, seq);
        return waitForIdle(env);
    }

    void
    testPassThatThrows(char const* name, std::function<void(ThrowingNodeStore&)> const& arm)
    {
        testcase(name);

        // Declared before the Env, which reads through it until the Env is gone.
        ThrowingNodeStore store;
        bool stopped = false;
        jtx::Env env{
            *this,
            store.makeConfig(),
            std::make_unique<CheckMessageLogs>("Ledger cleaner pass stopped by", &stopped)};

        env.close();
        env.close();
        env.close();
        auto const target = env.closed()->header().seq;

        // The node database cached what the closes stored. Emptied, so that the pass reads the
        // ledger header from the backend, and that read throws.
        env.app().getNodeStore().sweep();
        arm(store);
        auto const idle = cleanAndWait(env, target, stopped);
        store.arm(false);
        // A cleaner that is not idle can still write the flag, so the test stops here.
        if (!BEAST_EXPECT(idle))
            return;

        auto const thrown = store.thrown();
        BEAST_EXPECT(thrown > 0);

        // The exception handler abandoned the pass, which reports no range.
        BEAST_EXPECT(stopped);
        auto const abandoned = report(env);
        BEAST_EXPECT(!abandoned.isMember(jss::min_ledger));
        BEAST_EXPECT(!abandoned.isMember(jss::max_ledger));

        // The thread is still there: a pass over another ledger runs to its end. A pass that
        // cannot clean its ledger tries again without limit. The pass is not abandoned either, so
        // idle with no log of a stopped pass means the ledger was cleaned.
        if (!BEAST_EXPECT(cleanAndWait(env, target - 1, stopped)))
            return;
        BEAST_EXPECT(!stopped);

        // The ledger whose read threw can be cleaned as well, now that the store can be read.
        if (!BEAST_EXPECT(cleanAndWait(env, target, stopped)))
            return;
        BEAST_EXPECT(!stopped);

        BEAST_EXPECT(store.thrown() == thrown);
    }

    void
    run() override
    {
        testPassThatThrows(
            "A pass that throws leaves the cleaner usable", [](auto& store) { store.arm(true); });
        testPassThatThrows(
            "A pass that throws a non-exception leaves the cleaner usable",
            [](auto& store) { store.armNotAnException(); });
    }
};

BEAST_DEFINE_TESTSUITE(LedgerCleaner, app, xrpl);

}  // namespace xrpl::test
