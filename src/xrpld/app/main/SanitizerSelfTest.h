#pragma once

// cmake/XrplSanitizers.cmake defines SANITIZERS for a build with a sanitizer.
#ifdef SANITIZERS

namespace xrpl {

/**
 * Cause one finding for each sanitizer of this build: a data race
 * (ThreadSanitizer), a memory leak (AddressSanitizer), a read of an
 * uninitialized value (MemorySanitizer) and a signed integer overflow
 * (UndefinedBehaviorSanitizer).
 *
 * The install test of a sanitizer package uses the reports to check that they
 * name functions and source files, and that suppressions match them.
 *
 * @note MemorySanitizer and UndefinedBehaviorSanitizer stop the process at a
 *       finding, so their findings come last, and a build with both shows
 *       only the first one.
 */
void
runSanitizerSelfTest();

}  // namespace xrpl

#endif  // SANITIZERS
