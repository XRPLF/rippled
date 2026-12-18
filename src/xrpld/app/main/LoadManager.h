#pragma once

#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace xrpl {

class Application;

/**
 * Runs a thread that checks for server stalls once a tick, which is a second
 * in production. The same tick updates the local load fee.
 *
 * While the job queue is overloaded, a tick asks LoadFeeTrack to raise the
 * local load fee. Otherwise it asks LoadFeeTrack to lower it. No other
 * production code raises or lowers that fee. After stop() the fee stays
 * where it is. When Config::localLoadFeeUpdatesEnabled is false, ticks skip
 * this update. The fee then stays normal. The stall checks still run.
 *
 * @code
 *   Application --start(), activateStallDetector(), stop()--> LoadManager
 *   NetworkOPs  --heartbeat()---------------------------------> LoadManager
 *
 *   LoadManager thread, once a tick
 *        |
 *        +-- stall check, when armed --> warning logs, then logicError()
 *        +-- if Config::localLoadFeeUpdatesEnabled
 *              JobQueue::isOverloaded()
 *                true  --> LoadFeeTrack::raiseLocalFee()
 *                false --> LoadFeeTrack::lowerLocalFee()
 *                fee changed --> job --> NetworkOPs::reportFeeChange()
 * @endcode
 *
 * A caller must stop it before the job queue and the other services its
 * thread calls. Application does so at shutdown.
 *
 * The stall checks read time from the clock passed to makeLoadManager(). The
 * thread itself sleeps on the real steady clock, one tick interval at a time.
 * A test can pass a TestStopwatch and a short tick interval, so a stall shows
 * up without waiting for it in real time.
 * A test can also stop the thread and call tick(), so that it decides when a
 * tick occurs.
 */
class LoadManager
{
    LoadManager(
        Application& app,
        beast::Journal journal,
        Stopwatch const& clock,
        std::chrono::milliseconds tickInterval);

public:
    /**
     * How long the thread sleeps between ticks in production.
     */
    static constexpr std::chrono::milliseconds kTickInterval{std::chrono::seconds{1}};

    /**
     * How long a stall lasts before it is first reported. Further reports
     * follow at each multiple of it.
     */
    static constexpr std::chrono::seconds kStallReportInterval{10};

    LoadManager() = delete;
    LoadManager(LoadManager const&) = delete;
    LoadManager&
    operator=(LoadManager const&) = delete;

    /**
     * Destroy the manager.
     *
     * The destructor returns only after the thread has stopped.
     */
    ~LoadManager();

    /**
     * Turn on stall detection.
     *
     * The stall detector begins in a disabled state. After this function
     * is called, it will report stalls using a separate thread whenever
     * the reset function is not called at least once per 10 seconds.
     *
     * @see heartbeat
     */
    // VFALCO NOTE it seems that the stall detector has an "armed" state
    //             to prevent it from going off during program startup if
    //             there's a lengthy initialization operation taking place?
    void
    activateStallDetector();

    /**
     * Reset the stall detection timer.
     *
     * A dedicated thread monitors the stall timer, and if too much
     * time passes it will produce log warnings.
     */
    void
    heartbeat();

    //--------------------------------------------------------------------------

    void
    start();

    void
    stop();

    /**
     * Does the work of one tick. It checks for a stall when the detector is
     * armed. Then it updates the fee, if Config::localLoadFeeUpdatesEnabled
     * is true. It calls raiseLocalFee() while the job queue is overloaded.
     * Otherwise it calls lowerLocalFee(). When the fee changed, it posts a
     * job that calls NetworkOPs::reportFeeChange().
     *
     * The thread calls it once a tick. Any thread can call it.
     */
    void
    tick();

private:
    /**
     * Runs the thread until stop() is called. It sleeps one tick interval
     * at a time and calls tick() after each one.
     */
    void
    run();

private:
    Application& app_;
    beast::Journal const journal_;
    Stopwatch const& clock_;
    std::chrono::milliseconds const tickInterval_;

    std::thread thread_;
    std::mutex mutex_;  // Guards lastHeartbeat_, armed_, cv_
    std::condition_variable cv_;
    bool stop_ = false;

    // Detect server stalls
    Stopwatch::TimePoint lastHeartbeat_;
    bool armed_;

    friend std::unique_ptr<LoadManager>
    makeLoadManager(
        Application& app,
        beast::Journal journal,
        Stopwatch const& clock,
        std::chrono::milliseconds tickInterval);
};

/**
 * Creates a LoadManager. Call start() to run its thread.
 *
 * @param app The application whose services the thread calls.
 * @param journal Where stall reports and fee changes are logged.
 * @param clock The time source for heartbeats and stall checks.
 * @param tickInterval How long the thread sleeps between ticks. More than
 *        zero and at most a second: stall reports need a tick in every
 *        second, or one can be skipped.
 * @return The new LoadManager.
 */
std::unique_ptr<LoadManager>
makeLoadManager(
    Application& app,
    beast::Journal journal,
    Stopwatch const& clock,
    std::chrono::milliseconds tickInterval);

}  // namespace xrpl
