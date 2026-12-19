#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/LoadManager.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/server/LoadFeeTrack.h>

#include <chrono>
#include <memory>
#include <thread>

namespace xrpl::test {

class LoadManager_test : public beast::unit_test::Suite
{
    // A short tick, so that the manager updates the fee many times in a short test.
    static constexpr std::chrono::milliseconds kTickInterval{10};

    // The longest time that a test waits for the manager to change the fee.
    static constexpr std::chrono::seconds kTimeout{30};

    // A latency far above the target of the job type, so that one sample overloads the queue.
    static constexpr std::chrono::seconds kOverloadLatency{60};

    /**
     * Keeps the job queue overloaded. One sample stays in the load monitor for less than a
     * second, so the caller must call this function again while it needs the overload.
     *
     * @param jobQueue The job queue to overload.
     */
    static void
    overload(JobQueue& jobQueue)
    {
        if (!jobQueue.isOverloaded())
            jobQueue.addLoadEvents(JtClient, 1, kOverloadLatency);
    }

    /**
     * Polls a condition until it is true or kTimeout has passed.
     *
     * @tparam Condition A callable that returns a bool.
     * @param condition The condition to poll.
     * @return True if the condition became true before the timeout.
     */
    template <class Condition>
    static bool
    waitFor(Condition&& condition)
    {
        auto const deadline = std::chrono::steady_clock::now() + kTimeout;
        while (!condition())
        {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return true;
    }

    /**
     * Replaces the load manager of the application with one that has a short tick.
     *
     * @param env The environment whose application the new manager uses.
     * @return The new manager, which is running.
     */
    static std::unique_ptr<LoadManager>
    startFastManager(jtx::Env& env)
    {
        env.app().getLoadManager().stop();
        auto manager = makeLoadManager(env.app(), env.journal, stopwatch(), kTickInterval);
        manager->start();
        return manager;
    }

    void
    testFeeUpdatesEnabled()
    {
        testcase("Fee updates enabled");

        using namespace jtx;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->localLoadFeeUpdatesEnabled = true;
                    return cfg;
                })};
        auto& jobQueue = env.app().getJobQueue();
        auto const& feeTrack = env.app().getFeeTrack();
        auto const manager = startFastManager(env);

        BEAST_EXPECT(feeTrack.getLocalFee() == LoadFeeTrack::getLoadBase());

        // The manager raises the fee while the job queue is overloaded.
        BEAST_EXPECT(waitFor([&] {
            overload(jobQueue);
            return feeTrack.getLocalFee() > LoadFeeTrack::getLoadBase();
        }));

        // The manager lowers the fee to normal after the overload ends.
        BEAST_EXPECT(waitFor([&] { return !feeTrack.isLoadedLocal(); }));
        BEAST_EXPECT(feeTrack.getLocalFee() == LoadFeeTrack::getLoadBase());
    }

    void
    testFeeUpdatesDisabled()
    {
        testcase("Fee updates disabled");

        using namespace jtx;
        Env env{*this};
        BEAST_EXPECT(!env.app().config().localLoadFeeUpdatesEnabled);
        auto& jobQueue = env.app().getJobQueue();
        auto const& feeTrack = env.app().getFeeTrack();
        auto const manager = startFastManager(env);

        // The fee stays normal during many ticks with an overloaded job queue.
        auto const end = std::chrono::steady_clock::now() + 20 * kTickInterval;
        while (std::chrono::steady_clock::now() < end)
        {
            overload(jobQueue);
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        BEAST_EXPECT(!feeTrack.isLoadedLocal());
    }

public:
    void
    run() override
    {
        testFeeUpdatesEnabled();
        testFeeUpdatesDisabled();
    }
};

BEAST_DEFINE_TESTSUITE(LoadManager, app, xrpl);

}  // namespace xrpl::test
