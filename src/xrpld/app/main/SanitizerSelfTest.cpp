#include <xrpld/app/main/SanitizerSelfTest.h>

// Every defect in this file is deliberate. The install test of the sanitizer
// packages looks for these function names and this file name in the reports,
// so no suppression file and no ignorelist may name them. Each function is
// noinline, so that it has its own frame in the report.
#ifdef SANITIZERS

#ifdef XRPL_UBSAN
#include <limits>
#endif
#ifdef XRPL_MSAN
#include <iostream>
#include <memory>
#endif
#ifdef XRPL_TSAN
#include <thread>
#endif

namespace xrpl {

namespace {

#ifdef XRPL_TSAN
// The variable is volatile to keep each access, and not atomic so that the
// writes race.
int volatile gSanitizerSelfTestShared = 0;

/**
 * Write a variable that another thread also writes, with no lock.
 */
[[gnu::noinline]] void
sanitizerSelfTestRace()
{
    gSanitizerSelfTestShared = gSanitizerSelfTestShared + 1;
}

/**
 * Wait until the first thread wrote the variable, because ThreadSanitizer can
 * miss a race between two accesses at the same instant.
 *
 * @note The function is not instrumented, so that the wait gives
 *       ThreadSanitizer no order between the two writes.
 */
[[gnu::noinline, gnu::no_sanitize("thread")]] void
waitForFirstWrite()
{
    while (gSanitizerSelfTestShared == 0)
        std::this_thread::yield();
}
#endif  // XRPL_TSAN

#ifdef XRPL_ASAN
/**
 * Allocate a block and lose the only pointer to it.
 */
[[gnu::noinline]] void
sanitizerSelfTestLeak()
{
    // The pointer is volatile to keep the allocation. GCC warns about a
    // write-only variable.
    [[maybe_unused]] int const* volatile block = new int{0};
    block = nullptr;
}
#endif  // XRPL_ASAN

#ifdef XRPL_UBSAN
/**
 * Add one to the largest value of a signed integer.
 */
[[gnu::noinline]] void
sanitizerSelfTestOverflow()
{
    // The value is volatile to keep the addition.
    int volatile value = std::numeric_limits<int>::max();
    value = value + 1;
}
#endif  // XRPL_UBSAN

#ifdef XRPL_MSAN
/**
 * Branch on a value that was never written.
 */
[[gnu::noinline]] void
sanitizerSelfTestUninitialized()
{
    // The value is volatile to keep the read.
    auto const value = std::make_unique_for_overwrite<int volatile>();
    if (*value > 0)
        std::cout << "The value is positive." << std::endl;
}
#endif  // XRPL_MSAN

}  // namespace

void
runSanitizerSelfTest()
{
#ifdef XRPL_TSAN
    std::thread writer{[] {
        waitForFirstWrite();
        sanitizerSelfTestRace();
    }};
    sanitizerSelfTestRace();
    writer.join();
#endif

#ifdef XRPL_ASAN
    sanitizerSelfTestLeak();
#endif

#ifdef XRPL_MSAN
    sanitizerSelfTestUninitialized();
#endif

#ifdef XRPL_UBSAN
    // This is last, because UndefinedBehaviorSanitizer stops the process at a
    // finding.
    sanitizerSelfTestOverflow();
#endif
}

}  // namespace xrpl

#endif  // SANITIZERS
