#pragma once

#include <cstdint>

namespace test {

/**
 * @brief Return whether OpenSSL counts its allocations in this test binary.
 *
 * OpenSSL accepts new allocation functions only before its first allocation, and static
 * initializers of libxrpl already hash. So the counter is installed by a static initializer that
 * runs before all others. That is possible only on Linux (GCC and Clang `init_priority`).
 *
 * @return True if the counter is installed.
 */
bool
allocCounterInstalled();

/**
 * @brief Return the number of allocations that OpenSSL made since the counter was installed.
 *
 * @return The count, or 0 if the counter is not installed.
 */
std::uint64_t
allocCount();

}  // namespace test
