#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>

#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace xrpl::test {

/**
 * What the sinks of a ThrowingLogs share with the test.
 */
struct ThrowingSinkState
{
    /**
     * Guards the other members.
     */
    std::mutex mutex;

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
    arm()
    {
        std::scoped_lock const lock(mutex);
        armed = true;
        thread.reset();
    }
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
    ThrowingSinkState& state_;
    std::string partition_;
    std::string trigger_;

    class Sink : public beast::Journal::Sink
    {
        ThrowingSinkState& state_;
        bool throws_;
        std::string const& trigger_;

    public:
        /**
         * @param state What the sink shares with the test.
         * @param throws Whether this sink is the one of the chosen partition.
         * @param trigger The start of the trace line that arms the sink. When
         *        it is empty, no line arms the sink.
         */
        Sink(ThrowingSinkState& state, bool throws, std::string const& trigger)
            : beast::Journal::Sink(beast::Severity::Error, false)
            , state_(state)
            , throws_(throws)
            , trigger_(trigger)
        {
        }

        [[nodiscard]] bool
        active(beast::Severity level) const override
        {
            if (throws_ && level == beast::Severity::Trace)
            {
                std::scoped_lock const lock(state_.mutex);
                if (state_.armed && (!state_.thread || state_.thread == std::this_thread::get_id()))
                {
                    state_.armed = false;
                    throw std::runtime_error("journal failed");
                }
                // The sink must receive each trace line to find the one that arms it.
                return !trigger_.empty();
            }
            return level >= beast::Severity::Error;
        }

        void
        write(beast::Severity level, std::string const& text) override
        {
            std::scoped_lock const lock(state_.mutex);
            if (throws_ && level == beast::Severity::Trace && !trigger_.empty() &&
                text.starts_with(trigger_))
            {
                state_.armed = true;
                state_.thread = std::this_thread::get_id();
            }
            if (level != beast::Severity::Error)
                return;
            state_.errorLines += text;
            state_.errorLines += '\n';
        }

        void
        writeAlways(beast::Severity level, std::string const& text) override
        {
            write(level, text);
        }
    };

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
        ThrowingSinkState& state,
        std::string_view partition,
        std::string_view trigger = {})
        : Logs(beast::Severity::Trace), state_(state), partition_(partition), trigger_(trigger)
    {
    }

    /**
     * @param partition The name of the log partition of the new sink.
     * @return A sink that keeps each line at error severity, and that fails
     *         when @p partition is the chosen one.
     */
    std::unique_ptr<beast::Journal::Sink>
    makeSink(std::string const& partition, beast::Severity) override
    {
        return std::make_unique<Sink>(state_, partition == partition_, trigger_);
    }
};

}  // namespace xrpl::test
