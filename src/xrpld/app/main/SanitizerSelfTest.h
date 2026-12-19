#pragma once

// cmake/Settings.cmake defines SANITIZERS for a build with a sanitizer.
#ifdef SANITIZERS

namespace xrpl {

/**
 * Cause one finding for each sanitizer of this build, to show a report.
 */
void
runSanitizerSelfTest();

}  // namespace xrpl

#endif  // SANITIZERS
