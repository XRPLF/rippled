#pragma once

#include <xrpld/app/main/Application.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/Job.h>

#include <boost/asio/basic_waitable_timer.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace xrpl {

/**
 * This class is an "active" object. It maintains its own timer
 * and dispatches work to a job queue. Implementations derive
 * from this class and override the abstract hook functions in
 * the base.
 *
 * This class implements an asynchronous loop:
 *
 * 1. The entry point is `setTimer`.
 *
 * 2. After `timerInterval_`, `queueJob` is called, which schedules a job to
 *    call `invokeOnTimer` (or loops back to setTimer if there are too many
 *    concurrent jobs).
 *
 * 3. The job queue calls `invokeOnTimer` which either breaks the loop if
 *    `isDone` or calls `onTimer`.
 *
 * 4. `onTimer` is the only "real" virtual method in this class. It is the
 *    callback for when the timeout expires. Generally, its only responsibility
 *    is to set `failed_ = true`. However, if it wants to implement a policy of
 *    retries, then it has a chance to just increment a count of expired
 *    timeouts.
 *
 * 5. Once `onTimer` returns, if the object is still not `isDone`, then
 *    `invokeOnTimer` sets another timeout by looping back to setTimer.
 *
 * This loop executes concurrently with another asynchronous sequence,
 * implemented by the subtype, that is trying to make progress and eventually
 * set `complete_ = true`. While it is making progress but not complete, it
 * should set `progress_ = true`, which is passed to onTimer so it can decide
 * whether to postpone failure and reset the timeout. However, if it can
 * complete all its work in one synchronous step (while it holds the lock), then
 * it can ignore `progress_`.
 */
class TimeoutCounter
{
public:
    /**
     * Job name of the ledger-acquisition lane.
     *
     * Shared with InboundLedger, which passes it as its job name, so the
     * counters that attribute deferrals and timeouts to this lane compare
     * against the same string the lane is registered under. Two independent
     * literals would drift apart silently: the metrics would read zero with
     * no build error and no failing test.
     */
    static constexpr char kLedgerAcquireJobName[] = "InboundLedger";

    /**
     * Cancel the task by marking it as failed if the task is not done.
     * @note this function does not attempt to cancel the scheduled timer or
     *       to remove the queued job if any. When the timer expires or
     *       the queued job starts, however, the code will see that
     *       the task is done and returns immediately, if it can lock
     *       the weak pointer of the task.
     */
    virtual void
    cancel();

    virtual ~TimeoutCounter() = default;

protected:
    using ScopedLockType = std::unique_lock<std::recursive_mutex>;

    struct QueueJobParameter
    {
        JobType jobType;
        std::string jobName;
        std::optional<std::uint32_t> jobLimit;
    };

    TimeoutCounter(
        Application& app,
        UInt256 const& targetHash,
        std::chrono::milliseconds timeoutInterval,
        QueueJobParameter&& jobParameter,
        beast::Journal journal);

    /**
     * Schedule a call to queueJob() after timerInterval_.
     */
    void
    setTimer(ScopedLockType&);

    /**
     * Queue a job to call invokeOnTimer().
     */
    void
    queueJob(ScopedLockType&);

    /**
     * Hook called from invokeOnTimer().
     *
     * @param progress Whether the subtype recorded progress since the
     *        last call.
     * @param sl Proof mtx_ is held. mtx_ is recursive, so a nested lock taken
     *        inside the call does not release it.
     */
    virtual void
    onTimer(bool progress, ScopedLockType& sl) = 0;

    /**
     * Return a weak pointer to this.
     */
    virtual std::weak_ptr<TimeoutCounter>
    pmDowncast() = 0;

    bool
    isDone() const
    {
        return complete_ || failed_;
    }

    // Used in this class for access to boost::asio::io_context and
    // xrpl::Overlay. Used in subtypes for the kitchen sink.
    Application& app_;
    beast::Journal journal_;
    mutable std::recursive_mutex mtx_;

    /**
     * The hash of the object (in practice, always a ledger) we are trying to
     * fetch.
     */
    UInt256 const hash_;
    int timeouts_{0};
    bool complete_{false};
    bool failed_{false};
    /**
     * Whether forward progress has been made.
     */
    bool progress_{false};
    /**
     * The minimum time to wait between calls to execute().
     */
    std::chrono::milliseconds timerInterval_;

    QueueJobParameter queueJobParameter_;

    /**
     * Whether this counter belongs to ledger acquisition.
     *
     * Deferrals and timeouts are recorded in this base class, so they would
     * otherwise pool every subclass together: a saturated replay lane would
     * look exactly like a stalled ledger acquisition. The job name already
     * identifies the subclass, so it is the cheapest discriminator available
     * and needs no extra state.
     *
     * @return True for the InboundLedger lane, false for every other.
     */
    [[nodiscard]] bool
    isLedgerAcquisition() const
    {
        return queueJobParameter_.jobName == kLedgerAcquireJobName;
    }

private:
    /**
     * Calls onTimer() if in the right state.
     *  Only called by queueJob().
     */
    void
    invokeOnTimer();

    boost::asio::basic_waitable_timer<std::chrono::steady_clock> timer_;
};

}  // namespace xrpl
