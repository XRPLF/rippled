#include <xrpld/perflog/detail/PerfLogImp.h>

#include <xrpld/app/main/Application.h>

#ifdef XRPL_ENABLE_TELEMETRY
// Only the recording calls below and the metric macros' expansion name the
// registry, and neither survives with telemetry compiled out.
#include <xrpl/telemetry/MetricsRegistry.h>
#endif

#include <xrpl/basics/Log.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/core/CurrentThreadName.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobTypes.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/telemetry/MetricMacros.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <ios>
#include <memory>
#include <mutex>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl::perf {

PerfLogImp::Counters::Counters(
    std::span<NullTerminatedView const> methodNames,
    JobTypes const& jobTypes)
{
    // Only a name that got a counter is kept, so labels and rpc hold the same set
    // and countersJson() reports each counter once. Keeping a repeated name would
    // add its counter to the totals twice, because the assertion below is compiled
    // out of a release build.
    labels.reserve(methodNames.size());
    rpc.reserve(methodNames.size());
    for (auto const& name : methodNames)
    {
        auto const inserted = rpc.try_emplace(name).second;
        if (!inserted)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::perf::PerfLogImp::Counters::Counters : method name is unique");
            continue;
            // LCOV_EXCL_STOP
        }
        labels.push_back(name);
    }

    jq.reserve(jobTypes.size());
    for (auto const& [jobType, _] : jobTypes)
    {
        auto const inserted = jq.emplace(jobType, Jq()).second;
        if (!inserted)
        {
            // Nothing else inserts into jq, so a job type cannot repeat.
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::perf::PerfLogImp::Counters::Counters : failed to insert job type");
            // LCOV_EXCL_STOP
        }
    }
}

json::Value
PerfLogImp::Counters::countersJson() const
{
    json::Value rpcobj(json::ValueType::Object);
    // totalRpc represents all rpc methods. All that started, finished, etc.
    Rpc totalRpc;
    // Walked by label rather than by map entry, so that each key can be reported
    // as a C string. The constructor gives rpc an entry per label, so the lookup
    // succeeds; it is a find rather than an at() because this runs on the logging
    // thread, where a throw would end the process.
    for (auto const& label : labels)
    {
        auto const entry = rpc.find(label);
        if (entry == rpc.end())
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::perf::PerfLogImp::Counters::countersJson : label has a counter");
            continue;
            // LCOV_EXCL_STOP
        }
        auto const& counter = entry->second;

        Rpc value;
        {
            std::scoped_lock const lock(counter.mutex);
            if ((counter.value.started == 0u) && (counter.value.finished == 0u) &&
                (counter.value.errored == 0u))
            {
                continue;
            }
            value = counter.value;
        }

        json::Value p(json::ValueType::Object);
        p[jss::started] = std::to_string(value.started);
        totalRpc.started += value.started;
        p[jss::finished] = std::to_string(value.finished);
        totalRpc.finished += value.finished;
        p[jss::errored] = std::to_string(value.errored);
        totalRpc.errored += value.errored;
        p[jss::duration_us] = std::to_string(value.duration.count());
        totalRpc.duration += value.duration;
        rpcobj[json::StaticString{label.asCString()}] = p;
    }

    if (totalRpc.started != 0u)
    {
        json::Value totalRpcJson(json::ValueType::Object);
        totalRpcJson[jss::started] = std::to_string(totalRpc.started);
        totalRpcJson[jss::finished] = std::to_string(totalRpc.finished);
        totalRpcJson[jss::errored] = std::to_string(totalRpc.errored);
        totalRpcJson[jss::duration_us] = std::to_string(totalRpc.duration.count());
        rpcobj[jss::total] = totalRpcJson;
    }

    json::Value jobQueueObj(json::ValueType::Object);
    // totalJq represents all jobs. All enqueued, started, finished, etc.
    Jq totalJq;
    for (auto const& proc : jq)
    {
        Jq value;
        {
            std::scoped_lock const lock(proc.second.mutex);
            if ((proc.second.value.queued == 0u) && (proc.second.value.started == 0u) &&
                (proc.second.value.finished == 0u))
            {
                continue;
            }
            value = proc.second.value;
        }

        json::Value j(json::ValueType::Object);
        j[jss::queued] = std::to_string(value.queued);
        totalJq.queued += value.queued;
        j[jss::started] = std::to_string(value.started);
        totalJq.started += value.started;
        j[jss::finished] = std::to_string(value.finished);
        totalJq.finished += value.finished;
        j[jss::queued_duration_us] = std::to_string(value.queuedDuration.count());
        totalJq.queuedDuration += value.queuedDuration;
        j[jss::running_duration_us] = std::to_string(value.runningDuration.count());
        totalJq.runningDuration += value.runningDuration;
        jobQueueObj[JobTypes::name(proc.first)] = j;
    }

    if (totalJq.queued != 0u)
    {
        json::Value totalJqJson(json::ValueType::Object);
        totalJqJson[jss::queued] = std::to_string(totalJq.queued);
        totalJqJson[jss::started] = std::to_string(totalJq.started);
        totalJqJson[jss::finished] = std::to_string(totalJq.finished);
        totalJqJson[jss::queued_duration_us] = std::to_string(totalJq.queuedDuration.count());
        totalJqJson[jss::running_duration_us] = std::to_string(totalJq.runningDuration.count());
        jobQueueObj[jss::total] = totalJqJson;
    }

    json::Value counters(json::ValueType::Object);
    // Be kind to reporting tools and let them expect rpc and jq objects
    // even if empty.
    counters[jss::rpc] = rpcobj;
    counters[jss::job_queue] = jobQueueObj;
    return counters;
}

json::Value
PerfLogImp::Counters::currentJson() const
{
    auto const present = SteadyClock::now();

    json::Value jobsArray(json::ValueType::Array);
    auto const jobs = [this] {
        std::scoped_lock const lock(jobsMutex);
        return this->jobs;
    }();

    for (auto const& j : jobs)
    {
        if (j.first == JtInvalid)
            continue;
        json::Value jobj(json::ValueType::Object);
        jobj[jss::job] = JobTypes::name(j.first);
        jobj[jss::duration_us] =
            std::to_string(std::chrono::duration_cast<Microseconds>(present - j.second).count());
        jobsArray.append(jobj);
    }

    json::Value methodsArray(json::ValueType::Array);
    std::vector<MethodStart> methods;
    {
        std::scoped_lock const lock(methodsMutex);
        methods.reserve(this->methods.size());
        for (auto const& m : this->methods)
            methods.push_back(m.second);
    }
    for (auto const& m : methods)
    {
        json::Value methodobj(json::ValueType::Object);
        // A key of rpc, per methods' declaration, so borrowed as above.
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
        methodobj[jss::method] = json::StaticString{m.first.data()};
        methodobj[jss::duration_us] =
            std::to_string(std::chrono::duration_cast<Microseconds>(present - m.second).count());
        methodsArray.append(methodobj);
    }

    json::Value current(json::ValueType::Object);
    current[jss::jobs] = jobsArray;
    current[jss::methods] = methodsArray;
    return current;
}

//-----------------------------------------------------------------------------

void
PerfLogImp::openLog()
{
    if (setup_.perfLog.empty())
        return;

    if (logFile_.is_open())
        logFile_.close();

    auto const logDir = setup_.perfLog.parent_path();
    if (!std::filesystem::is_directory(logDir))
    {
        std::error_code ec;
        std::filesystem::create_directories(logDir, ec);
        if (ec)
        {
            JLOG(j_.fatal()) << "Unable to create performance log "
                                "directory "
                             << logDir << ": " << ec.message();
            signalStop_();
            return;
        }
    }

    logFile_.open(setup_.perfLog.c_str(), std::ios::out | std::ios::app);

    if (!logFile_)
    {
        JLOG(j_.fatal()) << "Unable to open performance log " << setup_.perfLog << ".";
        signalStop_();
    }
}

void
PerfLogImp::run()
{
    beast::setCurrentThreadName("perflog");
    lastLog_ = SystemClock::now();

    while (true)
    {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (cond_.wait_until(lock, lastLog_ + setup_.logInterval, [&] { return stop_; }))
            {
                return;
            }
            if (rotate_)
            {
                openLog();
                rotate_ = false;
            }
        }
        report();
    }
}

void
PerfLogImp::report()
{
    if (!logFile_)
    {
        // If logFile_ is not writable do no further work.
        return;
    }

    auto const present = SystemClock::now();
    if (present < lastLog_ + setup_.logInterval)
        return;
    lastLog_ = present;

    json::Value report(json::ValueType::Object);
    report[jss::time] = to_string(std::chrono::floor<Microseconds>(present));
    {
        std::scoped_lock const lock{counters_.jobsMutex};
        report[jss::workers] = static_cast<unsigned int>(counters_.jobs.size());
    }
    report[jss::hostid] = hostname_;
    report[jss::counters] = counters_.countersJson();
    report[jss::nodestore] = json::ValueType::Object;
    app_.getNodeStore().getCountsJson(report[jss::nodestore]);
    report[jss::current_activities] = counters_.currentJson();
    app_.getOPs().stateAccounting(report);

    logFile_ << json::Compact{std::move(report)} << std::endl;
}

PerfLogImp::PerfLogImp(
    Setup setup,
    Application& app,
    std::span<NullTerminatedView const> methodNames,
    beast::Journal journal,
    std::function<void()>&& signalStop)
    : setup_(std::move(setup))
    , app_(app)
    , j_(journal)
    , signalStop_(std::move(signalStop))
    , counters_(methodNames, JobTypes::instance())
{
    openLog();
}

PerfLogImp::~PerfLogImp()
{
    stop();
}

namespace {

/**
 * Adds delta to the count of RPC requests currently executing. rpcStart()
 * and rpcEnd() both call it, so they use one name and description and
 * share one instrument.
 *
 * @param app The application, which holds the metrics registry.
 * @param delta +1 when a request starts, -1 when it ends.
 */
// app is not const. With telemetry on, the metric macro calls
// getMetricsRegistry(), which is non-const. Only the telemetry-off build,
// where the macro is empty, makes app look const.
void
addRpcInFlight(
    Application& app,  // NOLINT(misc-const-correctness)
    std::int64_t const delta)
{
    XRPL_METRIC_UPDOWN_ADD(
        app, "rpc_in_flight_requests", "RPC requests currently executing", delta);
}

}  // namespace

void
PerfLogImp::rpcStart(std::string_view method, std::uint64_t const requestId)
{
    auto const counter = counters_.rpc.find(method);
    if (counter == counters_.rpc.end())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::perf::PerfLogImp::rpcStart : valid method input");
        return;
        // LCOV_EXCL_STOP
    }

    {
        std::scoped_lock const lock(counter->second.mutex);
        ++counter->second.value.started;
    }
    {
        std::scoped_lock const lock(counters_.methodsMutex);
        // The key, not the method argument: what is stored has to outlive the call.
        counters_.methods[requestId] = {counter->first, SteadyClock::now()};
    }

    // Record RPC start in OTel metrics pipeline. Recorded after the locks
    // above are released: the OTel call path allocates and takes locks
    // inside the SDK, so holding methodsMutex across it would widen a
    // process-wide critical section for no reason. Mirrors rpcEnd().
#ifdef XRPL_ENABLE_TELEMETRY
    if (auto* mr = app_.getMetricsRegistry())
        mr->recordRpcStarted(method);
#endif

    // Paired with the matching -1 in rpcEnd(). Runs on the same path as
    // recordRpcStarted above, i.e. only after a methods-map entry exists for
    // this request.
    addRpcInFlight(app_, 1);
}

void
PerfLogImp::rpcEnd(std::string_view method, std::uint64_t const requestId, bool finish)
{
    auto const counter = counters_.rpc.find(method);
    if (counter == counters_.rpc.end())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::perf::PerfLogImp::rpcEnd : valid method input");
        return;
        // LCOV_EXCL_STOP
    }
    SteadyTimePoint startTime;
    {
        std::scoped_lock const lock(counters_.methodsMutex);
        auto const e = counters_.methods.find(requestId);
        if (e != counters_.methods.end())
        {
            startTime = e->second.second;
            counters_.methods.erase(e);
        }
        else
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::perf::PerfLogImp::rpcEnd : valid requestId input");
            // Without an entry, startTime stays default-initialized; returning
            // avoids recording a bogus (now - epoch) duration to the counters
            // and OTel histogram below. UNREACHABLE does not halt release builds.
            return;
            // LCOV_EXCL_STOP
        }
    }
    auto const durationUs =
        std::chrono::duration_cast<Microseconds>(SteadyClock::now() - startTime);
    {
        std::scoped_lock const lock(counter->second.mutex);
        if (finish)
        {
            ++counter->second.value.finished;
        }
        else
        {
            ++counter->second.value.errored;
        }
        counter->second.value.duration += durationUs;
    }

    // Record RPC completion in OTel metrics pipeline. Mirrors the
    // rpcStart() instrumentation so the finished/errored counters and
    // duration histogram advance with every call.
#ifdef XRPL_ENABLE_TELEMETRY
    if (auto* mr = app_.getMetricsRegistry())
    {
        if (finish)
        {
            mr->recordRpcFinished(method, durationUs.count());
        }
        else
        {
            mr->recordRpcErrored(method, durationUs.count());
        }
    }
#endif

    // Matching -1 for the +1 recorded in rpcStart(). Placed after the early
    // returns above so it runs only when this request's methods-map entry was
    // found (i.e. a +1 was recorded for it), keeping the in-flight count balanced.
    addRpcInFlight(app_, -1);
}

void
PerfLogImp::jobQueue(JobType const type, std::string const& name)
{
    auto const counter = counters_.jq.find(type);
    if (counter == counters_.jq.end())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::perf::PerfLogImp::jobQueue : valid job type input");
        return;
        // LCOV_EXCL_STOP
    }
    {
        std::scoped_lock const lock(counter->second.mutex);
        ++counter->second.value.queued;
    }

#ifdef XRPL_ENABLE_TELEMETRY
    // Record job enqueue in OTel metrics pipeline, after the lock above is
    // released so the SDK's work stays outside the critical section.
    //
    // Guarded because this runs three times per job, counting jobStart and
    // jobFinish below. recordJobQueued's body is compiled out, but the call is
    // not: the virtual getMetricsRegistry() and the JobTypes::name() map lookup
    // that builds its argument both still happen.
    if (auto* mr = app_.getMetricsRegistry())
        mr->recordJobQueued(JobTypes::name(type), name);
#endif
}

void
PerfLogImp::jobStart(
    JobType const type,
    std::string const& name,
    Microseconds dur,
    SteadyTimePoint startTime,
    int instance)
{
    auto const counter = counters_.jq.find(type);
    if (counter == counters_.jq.end())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::perf::PerfLogImp::jobStart : valid job type input");
        return;
        // LCOV_EXCL_STOP
    }

    {
        std::scoped_lock const lock(counter->second.mutex);
        ++counter->second.value.started;
        counter->second.value.queuedDuration += dur;
    }
    {
        std::scoped_lock const lock(counters_.jobsMutex);
        if (instance >= 0 && instance < counters_.jobs.size())
            counters_.jobs[instance] = {type, startTime};
    }

    // Record job start in OTel metrics pipeline, after the locks above are
    // released. jobsMutex is process-wide and taken by every worker thread
    // on every job, so the SDK's allocation and internal locking must not
    // run inside it.
#ifdef XRPL_ENABLE_TELEMETRY
    if (auto* mr = app_.getMetricsRegistry())
        mr->recordJobStarted(JobTypes::name(type), name, dur.count());
#endif
}

void
PerfLogImp::jobFinish(JobType const type, std::string const& name, Microseconds dur, int instance)
{
    auto const counter = counters_.jq.find(type);
    if (counter == counters_.jq.end())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::perf::PerfLogImp::jobFinish : valid job type input");
        return;
        // LCOV_EXCL_STOP
    }

    {
        std::scoped_lock const lock(counter->second.mutex);
        ++counter->second.value.finished;
        counter->second.value.runningDuration += dur;
    }
    {
        std::scoped_lock const lock(counters_.jobsMutex);
        if (instance >= 0 && instance < counters_.jobs.size())
            counters_.jobs[instance] = {JtInvalid, SteadyTimePoint()};
    }

    // Record job finish in OTel metrics pipeline, after the locks above
    // are released, for the same reason as jobStart().
#ifdef XRPL_ENABLE_TELEMETRY
    if (auto* mr = app_.getMetricsRegistry())
        mr->recordJobFinished(JobTypes::name(type), name, dur.count());
#endif
}

void
PerfLogImp::resizeJobs(int const resize)
{
    std::scoped_lock const lock(counters_.jobsMutex);
    if (resize > counters_.jobs.size())
        counters_.jobs.resize(resize, {JtInvalid, SteadyTimePoint()});
}

void
PerfLogImp::rotate()
{
    if (setup_.perfLog.empty())
        return;

    std::scoped_lock const lock(mutex_);
    rotate_ = true;
    cond_.notify_one();
}

void
PerfLogImp::start()
{
    if (!setup_.perfLog.empty())
        thread_ = std::thread(&PerfLogImp::run, this);
}

void
PerfLogImp::stop()
{
    if (thread_.joinable())
    {
        {
            std::scoped_lock const lock(mutex_);
            stop_ = true;
            cond_.notify_one();
        }
        thread_.join();
    }
}

//-----------------------------------------------------------------------------

PerfLog::Setup
setupPerfLog(Section const& section, std::filesystem::path const& configDir)
{
    PerfLog::Setup setup;
    std::string perfLog;
    set(perfLog, "perf_log", section);
    if (!perfLog.empty())
    {
        setup.perfLog = std::filesystem::path(perfLog);
        if (setup.perfLog.is_relative())
        {
            setup.perfLog = std::filesystem::absolute(configDir / setup.perfLog);
        }
    }

    std::uint64_t logInterval = 0;
    if (getIfExists(section, Keys::kLogInterval, logInterval))
        setup.logInterval = std::chrono::seconds(logInterval);
    return setup;
}

std::unique_ptr<PerfLog>
makePerfLog(
    PerfLog::Setup const& setup,
    Application& app,
    std::span<NullTerminatedView const> methodNames,
    beast::Journal journal,
    std::function<void()>&& signalStop)
{
    return std::make_unique<PerfLogImp>(setup, app, methodNames, journal, std::move(signalStop));
}

}  // namespace xrpl::perf
