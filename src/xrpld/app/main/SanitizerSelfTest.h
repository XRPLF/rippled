#pragma once

// cmake/XrplSanitizers.cmake defines SANITIZERS for a build with a sanitizer.
#ifdef SANITIZERS

namespace xrpl {

/**
 * Cause one finding for each sanitizer of this build: a data race
 * (ThreadSanitizer), a memory leak (AddressSanitizer) and a signed integer
 * overflow (UndefinedBehaviorSanitizer).
 *
 * The install test of a sanitizer package uses the reports to check that they
 * name functions and source files, and that suppressions match them.
 *
 * @note The overflow comes last, because UndefinedBehaviorSanitizer stops the
 *       process at a finding.
 */
void
runSanitizerSelfTest();

}  // namespace xrpl

#endif  // SANITIZERS
