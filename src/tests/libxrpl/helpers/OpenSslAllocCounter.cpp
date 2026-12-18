#include <helpers/OpenSslAllocCounter.h>

#include <openssl/crypto.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace test {

namespace {

std::atomic<std::uint64_t> gAllocations{0};

#if defined(__linux__)
/**
 * @brief Allocate memory for OpenSSL and count the call.
 *
 * @param size The number of bytes.
 * @return The memory.
 */
void*
countingMalloc(std::size_t size, char const*, int)
{
    ++gAllocations;
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): OpenSSL needs malloc-compatible memory.
    return std::malloc(size);
}

/**
 * @brief Resize memory for OpenSSL and count the call.
 *
 * @param ptr The memory to resize.
 * @param size The new number of bytes.
 * @return The memory.
 */
void*
countingRealloc(void* ptr, std::size_t size, char const*, int)
{
    ++gAllocations;
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): OpenSSL needs malloc-compatible memory.
    return std::realloc(ptr, size);
}

/**
 * @brief Free memory for OpenSSL.
 *
 * @param ptr The memory to free.
 */
void
countingFree(void* ptr, char const*, int)
{
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): OpenSSL needs malloc-compatible memory.
    std::free(ptr);
}

/**
 * @brief Install the counting functions before any other static initializer runs.
 */
struct InstallAllocCounter
{
    bool const installed =
        CRYPTO_set_mem_functions(countingMalloc, countingRealloc, countingFree) == 1;
};

// Priority 101 is the first one that programs may use, so this runs before the static
// initializers of libxrpl, which hash and so allocate in OpenSSL.
__attribute__((init_priority(101))) InstallAllocCounter const gInstallAllocCounter;
#endif

}  // namespace

bool
allocCounterInstalled()
{
#if defined(__linux__)
    return gInstallAllocCounter.installed;
#else
    return false;
#endif
}

std::uint64_t
allocCount()
{
    return gAllocations.load();
}

}  // namespace test
