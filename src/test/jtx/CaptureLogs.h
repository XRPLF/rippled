#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>

#include <cstddef>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

namespace xrpl::test {

/**
 * Counts how many times @p needle occurs in @p text.
 *
 * @param text The text to search, for example a captured log.
 * @param needle The text to count.
 * @return The number of occurrences that do not overlap, or 0 when
 *         @p needle is empty.
 */
[[nodiscard]] inline std::size_t
occurrences(std::string_view text, std::string_view needle)
{
    if (needle.empty())
        return 0;

    std::size_t count = 0;
    for (auto at = text.find(needle); at != std::string_view::npos;
         at = text.find(needle, at + needle.size()))
    {
        ++count;
    }
    return count;
}

/**
 * @brief Log manager for CaptureSinks. This class holds the stream
 * instance that is written to by the sinks. Upon destruction, all
 * contents of the stream are assigned to the string specified in the
 * ctor
 */
class CaptureLogs : public Logs
{
    std::mutex strmMutex_;
    std::stringstream strm_;
    std::string* pResult_;

    /**
     * @brief sink for writing all log messages to a stringstream
     */
    class CaptureSink : public beast::Journal::Sink
    {
        std::mutex& strmMutex_;
        std::stringstream& strm_;

    public:
        CaptureSink(beast::Severity threshold, std::mutex& mutex, std::stringstream& strm)
            : beast::Journal::Sink(threshold, false), strmMutex_(mutex), strm_(strm)
        {
        }

        void
        write(beast::Severity level, std::string const& text) override
        {
            std::scoped_lock const lock(strmMutex_);
            strm_ << text;
        }

        void
        writeAlways(beast::Severity level, std::string const& text) override
        {
            std::scoped_lock const lock(strmMutex_);
            strm_ << text;
        }
    };

public:
    explicit CaptureLogs(std::string* pResult) : Logs(beast::Severity::Info), pResult_(pResult)
    {
    }

    ~CaptureLogs() override
    {
        *pResult_ = strm_.str();
    }

    std::unique_ptr<beast::Journal::Sink>
    makeSink(std::string const& partition, beast::Severity threshold) override
    {
        return std::make_unique<CaptureSink>(threshold, strmMutex_, strm_);
    }
};

}  // namespace xrpl::test
