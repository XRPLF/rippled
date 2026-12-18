#pragma once

#include <ostream>
#include <sstream>
#include <streambuf>
#include <string>

namespace xrpl::test {

/**
 * Send a stream's output to a buffer of our own, and restore it when done.
 */
class StreamRedirectGuard
{
private:
    // The saved_ member is initialized from captured_.rdbuf(), so captured_
    // must stay declared before it.
    std::ostream& stream_;
    std::ostringstream captured_;
    std::streambuf* const saved_;

public:
    /**
     * Send the stream's output back where it went before.
     */
    ~StreamRedirectGuard()
    {
        stream_.rdbuf(saved_);
    }

    /**
     * Send the stream's output to this guard's own buffer.
     *
     * @param stream Stream to redirect for the guard's lifetime.
     */
    explicit StreamRedirectGuard(std::ostream& stream)
        : stream_(stream), saved_(stream.rdbuf(captured_.rdbuf()))
    {
    }

    StreamRedirectGuard(StreamRedirectGuard const&) = delete;
    StreamRedirectGuard&
    operator=(StreamRedirectGuard const&) = delete;

    /**
     * Read what the stream has written so far.
     *
     * @return Everything written to the stream since construction.
     */
    [[nodiscard]] std::string
    str() const
    {
        return captured_.str();
    }
};

}  // namespace xrpl::test
