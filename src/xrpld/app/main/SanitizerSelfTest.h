#pragma once

// The self-test exists only in a build with a sanitizer. The build defines
// SANITIZERS for such a build, see cmake/XrplSanitizers.cmake.
#ifdef SANITIZERS

namespace xrpl {

/**
 * Cause one finding for each sanitizer of this build.
 *
 * An installed sanitizer build uses this to show that its reports name
 * functions and source files, and that its suppressions match them.
 *
 * - ThreadSanitizer: a data race in sanitizerSelfTestRace().
 * - AddressSanitizer: a memory leak in sanitizerSelfTestLeak(), which
 *   LeakSanitizer reports when the process exits.
 * - UndefinedBehaviorSanitizer: a signed integer overflow in
 *   sanitizerSelfTestOverflow().
 *
 * @note The overflow comes last, because the default options of
 *       UndefinedBehaviorSanitizer stop the process at a finding.
 */
void
runSanitizerSelfTest();

}  // namespace xrpl

#endif  // SANITIZERS
