#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/main/LoadManager.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/server/LoadFeeTrack.h>

#include <chrono>
#include <memory>
#include <string>
#include <string_view>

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

        // Raise the fee far enough that one tick cannot make it normal again.
        for (auto i = 0uz; i < 3uz; ++i)
            feeTrack.raiseLocalFee();
        auto const raisedFee = feeTrack.getLocalFee();
        BEAST_EXPECT(raisedFee > LoadFeeTrack::getLoadBase());

        // Each tick lowers the fee, until it is normal.
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() < raisedFee);
        BEAST_EXPECT(feeTrack.isLoadedLocal());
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
        BEAST_EXPECT(!jobQueue.isOverloaded());

        feeTrack.raiseLocalFee();
        feeTrack.raiseLocalFee();
        auto const raisedFee = feeTrack.getLocalFee();
        BEAST_EXPECT(raisedFee > LoadFeeTrack::getLoadBase());

        // A tick does not lower the raised fee while the job queue is not overloaded.
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() == raisedFee);

        // A tick does not raise the fee more while the job queue is overloaded.
        overload(jobQueue);
        BEAST_EXPECT(jobQueue.isOverloaded());
        manager.tick();
        BEAST_EXPECT(feeTrack.getLocalFee() == raisedFee);
    }

    void
    testStallReports()
    {
        testcase("Stall reports");

        using namespace jtx;
        using namespace std::chrono_literals;
        Env env{*this};
        StreamSink sink{beast::Severity::Warning};
        TestStopwatch clock;
        auto const manager = makeLoadManager(env.app(), beast::Journal{sink}, clock);

        auto const reportCount = [&] {
            static constexpr std::string_view kReport = "Server stalled for ";
            auto const messages = sink.messages().str();
            auto count = 0uz;
            for (auto pos = messages.find(kReport); pos != std::string::npos;
                 pos = messages.find(kReport, pos + kReport.size()))
                ++count;
            return count;
        };
        auto const hasReport = [&](std::string const& text) {
            return sink.messages().str().contains(text);
        };

        // The detector does not report a stall before it is armed.
        clock.advance(LoadManager::kStallReportInterval);
        manager->tick();
        BEAST_EXPECT(reportCount() == 0);

        // The first report comes when the stall reaches the report interval.
        manager->activateStallDetector();
        clock.advance(LoadManager::kStallReportInterval - 1s);
        manager->tick();
        BEAST_EXPECT(reportCount() == 0);
        clock.advance(1s);
        manager->tick();
        BEAST_EXPECT(reportCount() == 1);
        BEAST_EXPECT(hasReport("Server stalled for 10 seconds."));

        // The next report comes at the next multiple of the report interval.
        clock.advance(1s);
        manager->tick();
        BEAST_EXPECT(reportCount() == 1);
        clock.advance(LoadManager::kStallReportInterval - 1s);
        manager->tick();
        BEAST_EXPECT(reportCount() == 2);
        BEAST_EXPECT(hasReport("Server stalled for 20 seconds."));

        // A heartbeat ends the stall.
        manager->heartbeat();
        clock.advance(LoadManager::kStallReportInterval - 1s);
        manager->tick();
        BEAST_EXPECT(reportCount() == 2);

        // A long stall also reports the state of the job queue.
        clock.advance(81s);
        manager->tick();
        BEAST_EXPECT(reportCount() == 3);
        BEAST_EXPECT(hasReport("Server stalled for 90 seconds."));
        BEAST_EXPECT(hasReport("JobQueue: "));
    }

public:
    void
    run() override
    {
        testFeeUpdatesEnabled();
        testFeeUpdatesEnabledNoOverload();
        testFeeUpdatesDisabled();
        testStallReports();
    }
};

BEAST_DEFINE_TESTSUITE(LoadManager, app, xrpl);

}  // namespace xrpl::test
