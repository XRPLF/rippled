#pragma once

#include <condition_variable>
#include <mutex>

#if defined(__APPLE__)
#include <pthread.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#endif

namespace xrpl {

#if defined(__APPLE__)
namespace detail {

/**
 * Count a recovered Darwin condition variable race (see waitOnCondVar) and
 * report it on stderr: the first 10, then at most one line a minute, each
 * with the running total and how many went unreported since the last line.
 */
inline void
noteRecoveredCondVarRace(char const* site) noexcept
{
    static std::atomic<std::uint64_t> recovered{0};
    static std::atomic<std::uint64_t> unreported{0};
    static std::atomic<std::int64_t> lastReported{0};  // steady clock, seconds

    auto const n = recovered.fetch_add(1, std::memory_order_relaxed) + 1;
    auto const now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
    auto last = lastReported.load(std::memory_order_relaxed);
    if (n > 10 &&
        (now - last < 60 ||
         !lastReported.compare_exchange_strong(last, now, std::memory_order_relaxed)))
    {
        unreported.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    lastReported.store(now, std::memory_order_relaxed);

    char when[32] = "?";
    std::time_t const t = std::time(nullptr);
    std::tm tm{};
    if (gmtime_r(&t, &tm) != nullptr)
        std::strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
    std::fprintf(
        stderr,
        "%s xrpld: recovered from the Darwin condition variable race "
        "(pthread_cond_wait EINVAL, errno EBUSY) in %s; %llu recovered since "
        "start, %llu unreported\n",
        when,
        site,
        static_cast<unsigned long long>(n),
        static_cast<unsigned long long>(unreported.exchange(0, std::memory_order_relaxed)));
}

}  // namespace detail
#endif

/**
 * Wait on `cv` as `cv.wait(lock)` does, recovering from one Darwin race.
 *
 * On Darwin, pthread_cond_wait returns EINVAL, with the mutex locked again,
 * when the kernel's condition variable wait fails with anything other than
 * ETIMEDOUT or EINTR. The kernel fails it with EBUSY when it already has a
 * waiter with the same sequence number ("thread entry with same sequence
 * already present"), a race between several threads waiting on one
 * condition variable. libc++'s condition_variable::wait is noexcept and
 * terminates the process on that EINVAL ("condition_variable wait failed:
 * Invalid argument").
 *
 * On Apple platforms, exactly EINVAL with errno EBUSY is treated as a
 * spurious wakeup: the mutex is held again, and callers re-check their
 * condition as after any wakeup. It is counted and reported on stderr.
 * Anything else still terminates, including EINVAL with errno 0 (misuse
 * found before the kernel call, such as a destroyed condition variable or
 * two mutexes on one condition variable) and a waiter that hits the race
 * more than 1000 times in a row. libuv handles the same race the same way
 * (libuv/libuv#4165). Elsewhere this is cv.wait(lock).
 *
 * @param site Names the caller in the report.
 */
inline void
waitOnCondVar(
    std::condition_variable& cv,
    std::unique_lock<std::mutex>& lock,
    char const* site) noexcept
{
#if defined(__APPLE__)
    if (!lock.owns_lock())
    {
        std::fprintf(stderr, "xrpld: condition_variable wait in %s without its lock\n", site);
        std::terminate();
    }

    int const savedErrno = errno;
    errno = 0;
    int const ec = pthread_cond_wait(cv.native_handle(), lock.mutex()->native_handle());
    int const waitErrno = errno;
    errno = savedErrno;

    thread_local unsigned racesInARow = 0;
    if (ec == 0)
    {
        racesInARow = 0;
        return;
    }
    if (ec == EINVAL && waitErrno == EBUSY && ++racesInARow <= 1000)
    {
        detail::noteRecoveredCondVarRace(site);
        return;
    }
    std::fprintf(
        stderr,
        "xrpld: condition_variable wait failed in %s: pthread_cond_wait returned "
        "%d (%s), errno %d, %u races in a row\n",
        site,
        ec,
        std::strerror(ec),
        waitErrno,
        racesInARow);
    std::terminate();
#else
    (void)site;
    cv.wait(lock);
#endif
}

}  // namespace xrpl
