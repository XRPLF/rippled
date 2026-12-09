#pragma once

// cmake/XrplSanitizers.cmake defines SANITIZERS for a build with a sanitizer.
#ifdef SANITIZERS

namespace xrpl {

/**
 * Cause one finding for each sanitizer of this build, for the install test of
 * a sanitizer package.
 */
void
runSanitizerSelfTest();

}  // namespace xrpl

#endif  // SANITIZERS
