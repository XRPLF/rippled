#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/LoadManager.h>
#include <xrpld/core/Config.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/server/LoadFeeTrack.h>

#include <chrono>
#include <memory>

namespace xrpl::test {

class LoadManager_test : public beast::unit_test::Suite
{
    // A latency far above the target of the job type, so that the samples overload the queue.
    static constexpr std::chrono::seconds kOverloadLatency{60};

    // The load monitor drops a quarter of its samples each second. With this number of samples,
    // the overload continues for some seconds.
    static constexpr int kOverloadSamples = 4;

    /**
     * Makes sure that the job queue is overloaded.
     *
     * @param jobQueue The job queue to overload.
     */
    static void
    overload(JobQueue& jobQueue)
    {
        if (!jobQueue.isOverloaded())
            jobQueue.addLoadEvents(JtClient, kOverloadSamples, kOverloadLatency);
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
        auto& manager = env.app().getLoadManager();

        // Stop the thread, so that only the test causes ticks.
        manager.stop();
        BEAST_EXPECT(!feeTrack.isLoadedLocal());

        // The fee track ignores the first raise in a row, so the second tick raises the fee.
        overload(jobQueue);
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() == LoadFeeTrack::getLoadBase());
        overload(jobQueue);
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() > LoadFeeTrack::getLoadBase());
    }

    void
    testFeeUpdatesEnabledNoOverload()
    {
        testcase("Fee updates enabled, no overload");

        using namespace jtx;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->localLoadFeeUpdatesEnabled = true;
                    return cfg;
                })};
        auto& feeTrack = env.app().getFeeTrack();
        auto& manager = env.app().getLoadManager();

        manager.stop();
        BEAST_EXPECT(!env.app().getJobQueue().isOverloaded());

        feeTrack.raiseLocalFee();
        feeTrack.raiseLocalFee();
        auto const raisedFee = feeTrack.getLocalFee();
        BEAST_EXPECT(raisedFee > LoadFeeTrack::getLoadBase());

        // Each tick lowers the fee, until it is normal.
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() < raisedFee);
        manager.tick();
        BEAST_EXPECT(!feeTrack.isLoadedLocal());
    }

    void
    testFeeUpdatesDisabled()
    {
        testcase("Fee updates disabled");

        using namespace jtx;
        Env env{*this};
        BEAST_EXPECT(!env.app().config().localLoadFeeUpdatesEnabled);
        auto& jobQueue = env.app().getJobQueue();
        auto& feeTrack = env.app().getFeeTrack();
        auto& manager = env.app().getLoadManager();

        manager.stop();

        // The ticks do not raise the fee while the job queue is overloaded.
        for (auto i = 0uz; i < 3uz; ++i)
        {
            overload(jobQueue);
            manager.tick();
        }
        BEAST_EXPECT(!feeTrack.isLoadedLocal());

        // The ticks do not lower a raised fee.
        feeTrack.raiseLocalFee();
        feeTrack.raiseLocalFee();
        auto const raisedFee = feeTrack.getLocalFee();
        BEAST_EXPECT(raisedFee > LoadFeeTrack::getLoadBase());
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() == raisedFee);
    }

public:
    void
    run() override
    {
        testFeeUpdatesEnabled();
        testFeeUpdatesEnabledNoOverload();
        testFeeUpdatesDisabled();
    }
};

BEAST_DEFINE_TESTSUITE(LoadManager, app, xrpl);

}  // namespace xrpl::test
