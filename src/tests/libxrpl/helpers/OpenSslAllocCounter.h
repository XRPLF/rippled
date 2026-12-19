#pragma once

#include <cstdint>

namespace test {

/**
 * @brief Return whether OpenSSL counts its allocations in this test binary.
 *
 * OpenSSL accepts new allocation functions only before its first allocation, and static
 * initializers of libxrpl already hash. So the counter is installed by a static initializer that
 * runs before all others. That is possible only on Linux (GCC and Clang `init_priority`), and
 * only if libxrpl is linked statically. The initializers of a shared libxrpl run before all
 * initializers of the test binary.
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

/**
 * @brief Make OpenSSL allocations fail while the object lives.
 *
 * The first `skip` allocations succeed, the next `count` allocations fail, and later allocations
 * succeed again. It has an effect only if the counter is installed. The destructor ends the
 * failures. Only one object may live at a time.
 */
class ScopedAllocFailure
{
public:
    /**
     * @brief Start the failures.
     *
     * @param skip The number of allocations that succeed first.
     * @param count The number of allocations that then fail.
     */
    explicit ScopedAllocFailure(std::uint64_t skip, std::uint64_t count = 1);

    /**
     * @brief End the failures.
     */
    ~ScopedAllocFailure();

    ScopedAllocFailure(ScopedAllocFailure const&) = delete;
    ScopedAllocFailure&
    operator=(ScopedAllocFailure const&) = delete;
};

}  // namespace test
