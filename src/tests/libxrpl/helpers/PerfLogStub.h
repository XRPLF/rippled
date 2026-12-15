#pragma once

#include <xrpl/core/Job.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/json/json_value.h>

#include <cstdint>
#include <string_view>

namespace xrpl::test {

/**
 * A `PerfLog` whose every method is a no-op returning a default.
 *
 * Derive from this and override only the methods a test cares about. Adding a
 * method to `PerfLog` then costs one stub here, not one per double.
 */
class PerfLogStub : public perf::PerfLog
{
public:
    void
    rpcStart(std::string_view, std::uint64_t) override
    {
    }

    void
    rpcFinish(std::string_view, std::uint64_t) override
    {
    }

    void
    rpcError(std::string_view, std::uint64_t) override
    {
    }

    void
    jobQueue(JobType const) override
    {
    }

    void
    jobStart(JobType const, Microseconds, SteadyTimePoint, int) override
    {
    }

    void
    jobFinish(JobType const, Microseconds, int) override
    {
    }

    [[nodiscard]] json::Value
    countersJson() const override
    {
        return {};
    }

    [[nodiscard]] json::Value
    currentJson() const override
    {
        return {};
    }

    void
    resizeJobs(int const) override
    {
    }

    void
    rotate() override
    {
    }
};

}  // namespace xrpl::test
