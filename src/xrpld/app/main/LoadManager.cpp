#include <xrpld/app/main/LoadManager.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/core/CurrentThreadName.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/to_string.h>  // IWYU pragma: keep
#include <xrpl/nodestore/Database.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/NetworkOPs.h>

#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace xrpl {

LoadManager::LoadManager(
    Application& app,
    beast::Journal journal,
    Stopwatch const& clock,
    std::chrono::milliseconds tickInterval)
    : app_(app), journal_(journal), clock_(clock), tickInterval_(tickInterval), armed_(false)
{
    XRPL_ASSERT(
        tickInterval_ > std::chrono::milliseconds::zero() && tickInterval_ <= kTickInterval,
        "xrpl::LoadManager::LoadManager : valid tick interval");
}

LoadManager::~LoadManager()
{
    try
    {
        stop();
    }
    catch (std::exception const& ex)
    {
        // Swallow the exception in a destructor.
        JLOG(journal_.warn()) << "std::exception in ~LoadManager.  " << ex.what();
    }
}

//------------------------------------------------------------------------------

void
LoadManager::activateStallDetector()
{
    std::scoped_lock const sl(mutex_);
    armed_ = true;
    lastHeartbeat_ = clock_.now();
}

void
LoadManager::heartbeat()
{
    auto const heartbeat = clock_.now();
    std::scoped_lock const sl(mutex_);
    lastHeartbeat_ = heartbeat;
}

//------------------------------------------------------------------------------

void
LoadManager::start()
{
    JLOG(journal_.debug()) << "Starting";
    XRPL_ASSERT(!thread_.joinable(), "xrpl::LoadManager::start : thread not joinable");

    thread_ = std::thread{&LoadManager::run, this};
}

void
LoadManager::stop()
{
    {
        std::scoped_lock const lock(mutex_);
        stop_ = true;
        // There is at most one thread waiting on this condition.
        cv_.notify_all();
    }
    if (thread_.joinable())
    {
        JLOG(journal_.debug()) << "Stopping";
        thread_.join();
    }
}

//------------------------------------------------------------------------------

void
LoadManager::run()
{
    beast::setCurrentThreadName("LoadManager");

    using namespace std::chrono_literals;
    using ClockType = std::chrono::steady_clock;

    auto nextTick = ClockType::now();
    bool const localLoadFeeUpdatesEnabled = app_.config().localLoadFeeUpdatesEnabled;

    // How long the node store reads must stay unhealthy, tick after tick, before the server stops.
    static constexpr auto kReadFailureStopDelay = 10s;
    std::optional<ClockType::time_point> unhealthySince;

    while (true)
    {
        // After a late wakeup, wait a full interval from now rather than
        // replaying every missed tick back-to-back, which would raise the
        // fee several times at once.
        nextTick += tickInterval_;
        if (auto const now = ClockType::now(); nextTick < now)
            nextTick = now + tickInterval_;

        std::unique_lock sl(mutex_);
        if (cv_.wait_until(sl, nextTick, [this] { return stop_; }))
            break;

        // Copy out shared data under a lock.  Use copies outside lock.
        auto const lastHeartbeat = lastHeartbeat_;
        auto const armed = armed_;
        sl.unlock();

        // Measure the amount of time we have been stalled, in seconds.
        using namespace std::chrono;
        auto const timeSpentStalled = duration_cast<seconds>(clock_.now() - lastHeartbeat);

        static constexpr auto kStallFatalLogMessageTimeLimit = 90s;
        static constexpr auto kStallLogicErrorTimeLimit = 600s;

        if (armed && (timeSpentStalled >= kStallReportInterval))
        {
            // Report the stalled condition every kStallReportInterval
            if ((timeSpentStalled % kStallReportInterval) == 0s)
            {
                if (timeSpentStalled < kStallFatalLogMessageTimeLimit)
                {
                    JLOG(journal_.warn())
                        << "Server stalled for " << timeSpentStalled.count() << " seconds.";

                    if (app_.getJobQueue().isOverloaded())
                    {
                        JLOG(journal_.warn()) << "JobQueue: " << app_.getJobQueue().getJson(0);
                    }
                }
                else
                {
                    JLOG(journal_.fatal())
                        << "Server stalled for " << timeSpentStalled.count() << " seconds.";
                    JLOG(journal_.fatal()) << "JobQueue: " << app_.getJobQueue().getJson(0);
                }
            }

            // A stall that reaches kStallLogicErrorTimeLimit means the stall
            // resolution code has failed. That is a logic error.
            if (timeSpentStalled >= kStallLogicErrorTimeLimit)
            {
                JLOG(journal_.fatal()) << "LogicError: Fatal server stall detected. Stalled time: "
                                       << timeSpentStalled.count() << "s";
                JLOG(journal_.fatal()) << "JobQueue: " << app_.getJobQueue().getJson(0);
                logicError("Fatal server stall detected");
            }
        }

        // A node store whose reads keep failing cannot build, validate or serve ledgers. Stop
        // with a clear reason, instead of at an arbitrary later point. A short burst of I/O
        // errors fills the failure set at once, so the reads must stay unhealthy at every tick for
        // kReadFailureStopDelay. A healthy tick restarts the count.
        if (app_.getNodeStore().readsHealthy())
        {
            unhealthySince.reset();
        }
        else if (!app_.isStopping())
        {
            auto const now = ClockType::now();
            if (!unhealthySince)
                unhealthySince = now;
            if (now - *unhealthySince >= kReadFailureStopDelay)
            {
                JLOG(journal_.fatal()) << "The node store reads keep failing. Stopping the server.";
                app_.signalStop("The node store reads keep failing");
            }
        }

        if (!localLoadFeeUpdatesEnabled)
            continue;

        bool change = false;
        if (app_.getJobQueue().isOverloaded())
        {
            JLOG(journal_.info()) << "Raising local fee (JQ overload): "
                                  << app_.getJobQueue().getJson(0);
            change = app_.getFeeTrack().raiseLocalFee();
        }
        else
        {
            change = app_.getFeeTrack().lowerLocalFee();
        }

        if (change)
        {
            // VFALCO TODO replace this with a Listener / observer and
            // subscribe in NetworkOPs or Application.
            //
            // Report from a job. A stall that holds the TxQ lock then cannot
            // block this thread or its stall checks. NetworkOPs outlives every
            // job. The queue refuses jobs only once it starts to stop.
            app_.getJobQueue().addJob(
                JtClientFeeChange, "ReportFee", [&ops = app_.getOPs()] { ops.reportFeeChange(); });
        }
    }
}

//------------------------------------------------------------------------------

std::unique_ptr<LoadManager>
makeLoadManager(
    Application& app,
    beast::Journal journal,
    Stopwatch const& clock,
    std::chrono::milliseconds tickInterval)
{
    return std::unique_ptr<LoadManager>{new LoadManager{app, journal, clock, tickInterval}};
}

}  // namespace xrpl
