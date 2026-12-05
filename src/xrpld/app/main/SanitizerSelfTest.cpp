#include <xrpld/app/main/SanitizerSelfTest.h>

// Every defect in this file is deliberate. The install test of the sanitizer
// packages looks for the names of these functions and of this file in the
// reports, see .github/workflows/reusable-package-test-install.yml. No
// suppression file and no ignorelist may name them.
#ifdef SANITIZERS

#ifdef XRPL_UBSAN
#include <limits>
#endif
#ifdef XRPL_TSAN
#include <thread>
#endif

namespace xrpl {

namespace {

#ifdef XRPL_TSAN
// Volatile, so that the compiler keeps each access. Not atomic, so that two
// threads which write it have a data race.
int volatile gSanitizerSelfTestShared = 0;

/**
 * Write a variable that another thread also writes, with no lock.
 *
 * @note No inlining, so that the function has its own frame in the report.
 */
[[gnu::noinline]] void
sanitizerSelfTestRace()
{
    gSanitizerSelfTestShared = gSanitizerSelfTestShared + 1;
}

/**
 * Wait until the first thread wrote the variable.
 *
 * ThreadSanitizer can miss a race when the two accesses occur at the same
 * instant, so the second thread writes only after the first one did. The
 * function has no instrumentation: ThreadSanitizer does not see the wait, and
 * thus gets no order between the two writes from it.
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
 *
 * @note No inlining, so that the function has its own frame in the report.
 */
[[gnu::noinline]] void
sanitizerSelfTestLeak()
{
    // Volatile, so that the compiler keeps the allocation. The pointer is
    // only written, which GCC reports for a variable without the attribute.
    [[maybe_unused]] int const* volatile block = new int{0};
    // The block is not freed on purpose.
    block = nullptr;
}
#endif  // XRPL_ASAN

#ifdef XRPL_UBSAN
/**
 * Add one to the largest value of a signed integer.
 *
 * @note No inlining, so that the function has its own frame in the report.
 */
[[gnu::noinline]] void
sanitizerSelfTestOverflow()
{
    // Volatile, so that the compiler does not know the value and keeps the
    // addition.
    int volatile value = std::numeric_limits<int>::max();
    value = value + 1;
}
#endif  // XRPL_UBSAN

}  // namespace

void
runSanitizerSelfTest()
{
#ifdef XRPL_TSAN
    // No lock, thread start or thread end is between the two writes, so
    // ThreadSanitizer has no order for them and reports a data race.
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

#ifdef XRPL_UBSAN
    sanitizerSelfTestOverflow();
#endif
}

}  // namespace xrpl

#endif  // SANITIZERS
