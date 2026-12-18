#include <test/app/AcquireTestHelpers.h>
#include <test/app/ThrowingNodeStore.h>
#include <test/jtx/Env.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/jss.h>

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

    void
    testPassThatThrows()
    {
        testcase("A pass that throws leaves the cleaner usable");

        // Declared before the Env, which reads through it until the Env is gone.
        ThrowingNodeStore store;
        jtx::Env env{*this, store.makeConfig()};

        env.close();
        env.close();
        env.close();
        auto const target = env.closed()->header().seq;

        // The node database cached what the closes stored. Emptied, so that the pass reads the
        // ledger header from the backend, and that read throws.
        env.app().getNodeStore().sweep();
        store.arm(true);
        clean(env, target);
        BEAST_EXPECT(waitForIdle(env));
        store.arm(false);

        auto const thrown = store.thrown();
        BEAST_EXPECT(thrown > 0);

        // A pass that was abandoned reports no range.
        auto const abandoned = report(env);
        BEAST_EXPECT(!abandoned.isMember(jss::min_ledger));
        BEAST_EXPECT(!abandoned.isMember(jss::max_ledger));

        // The thread is still there: a pass over another ledger runs to its end. A pass that
        // cannot clean its ledger tries again without limit, so idle means the ledger was cleaned.
        clean(env, target - 1);
        BEAST_EXPECT(waitForIdle(env));

        // The ledger whose read threw can be cleaned as well, now that the store can be read.
        clean(env, target);
        BEAST_EXPECT(waitForIdle(env));

        BEAST_EXPECT(store.thrown() == thrown);
    }

    void
    run() override
    {
        testPassThatThrows();
    }
};

BEAST_DEFINE_TESTSUITE(LedgerCleaner, app, xrpl);

}  // namespace xrpl::test
