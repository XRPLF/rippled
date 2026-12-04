#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/beast/utility/Journal.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace xrpl::test {

/**
 * What the sinks of a ThrowingLogs share with the test. The test and the sinks
 * read and write it through a Mutex.
 */
struct ThrowingSinkState
{
    /**
     * Each line at error severity, one per line.
     */
    std::string errorLines;

    /**
     * The next trace question of the chosen partition throws.
     */
    bool armed = false;

    /**
     * When set, only a trace question on this thread throws.
     */
    std::optional<std::thread::id> thread;

    /**
     * Makes the next question about the trace severity throw, one time, on
     * any thread.
     */
    void
    arm();
};

/**
 * A log manager whose journal of one partition fails one time, on demand.
 *
 * The sink of the chosen partition throws std::runtime_error with the text
 * `journal failed` at the next question about the trace severity, which is the
 * condition of a trace log statement. It does so after
 * ThrowingSinkState::arm(), on any thread, or after a trace line of that
 * partition with a given start, on the thread that wrote the line. Each sink
 * keeps the lines that the server writes at error severity and writes nothing
 * else.
 */
class ThrowingLogs : public Logs
{
    Mutex<ThrowingSinkState>& state_;
    std::string partition_;
    std::string trigger_;

public:
    /**
     * @param state Receives the lines at error severity. It must outlive the
     *        log manager.
     * @param partition The name of the log partition whose journal fails.
     * @param trigger The start of the trace line of that partition after
     *        which its sink throws. When it is empty, only
     *        ThrowingSinkState::arm() makes the sink throw.
     */
    ThrowingLogs(
        Mutex<ThrowingSinkState>& state,
        std::string_view partition,
        std::string_view trigger = {});

    /**
     * @param partition The name of the log partition of the new sink.
     * @param threshold Not used. Each sink has the error severity as its
     *        threshold.
     * @return A sink that keeps each line at error severity, and that fails
     *         when @p partition is the chosen one.
     */
    std::unique_ptr<beast::Journal::Sink>
    makeSink(std::string const& partition, beast::Severity threshold) override;
};

}  // namespace xrpl::test
