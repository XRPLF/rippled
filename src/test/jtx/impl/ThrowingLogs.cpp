#include <test/jtx/ThrowingLogs.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/beast/utility/Journal.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace xrpl::test {

namespace {

/**
 * A sink that keeps each line at error severity, and that throws on demand
 * when it is the sink of the chosen partition.
 */
class ThrowingSink : public beast::Journal::Sink
{
    Mutex<ThrowingSinkState>& state_;
    bool throws_;
    std::string const& trigger_;

public:
    /**
     * @param state What the sink shares with the test.
     * @param throws Whether this sink is the one of the chosen partition.
     * @param trigger The start of the trace line that arms the sink. When it
     *        is empty, no line arms the sink.
     */
    ThrowingSink(Mutex<ThrowingSinkState>& state, bool throws, std::string const& trigger)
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
            auto state = state_.lock();
            if (state->armed && (!state->thread || state->thread == std::this_thread::get_id()))
            {
                state->armed = false;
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
        auto state = state_.lock();
        if (throws_ && level == beast::Severity::Trace && !trigger_.empty() &&
            text.starts_with(trigger_))
        {
            state->armed = true;
            state->thread = std::this_thread::get_id();
        }
        if (level != beast::Severity::Error)
            return;
        state->errorLines += text;
        state->errorLines += '\n';
    }

    void
    writeAlways(beast::Severity level, std::string const& text) override
    {
        write(level, text);
    }
};

}  // namespace

void
ThrowingSinkState::arm()
{
    armed = true;
    thread.reset();
}

ThrowingLogs::ThrowingLogs(
    Mutex<ThrowingSinkState>& state,
    std::string_view partition,
    std::string_view trigger)
    : Logs(beast::Severity::Trace), state_(state), partition_(partition), trigger_(trigger)
{
}

std::unique_ptr<beast::Journal::Sink>
ThrowingLogs::makeSink(std::string const& partition, beast::Severity)
{
    return std::make_unique<ThrowingSink>(state_, partition == partition_, trigger_);
}

}  // namespace xrpl::test
