#include <tests/libxrpl/helpers/OpenSslAllocCounter.h>

#include <openssl/crypto.h>  // IWYU pragma: keep

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace test {

namespace {

std::atomic<std::uint64_t> gAllocations{0};
std::atomic<std::uint64_t> gSkip{0};
std::atomic<std::uint64_t> gFail{0};

#ifdef __linux__
/**
 * @brief Count down the allocations to skip, then the allocations to fail.
 *
 * @return True if this allocation must fail.
 */
bool
shouldFail()
{
    for (auto skip = gSkip.load(); skip > 0;)
    {
        if (gSkip.compare_exchange_weak(skip, skip - 1))
            return false;
    }
    for (auto fail = gFail.load(); fail > 0;)
    {
        if (gFail.compare_exchange_weak(fail, fail - 1))
            return true;
    }
    return false;
}

/**
 * @brief Allocate memory for OpenSSL and count the call.
 *
 * As the OpenSSL default does, a request for 0 bytes returns null without an allocation. Such a
 * request is not counted and cannot fail.
 *
 * @param size The number of bytes.
 * @return The memory, or null if size is 0 or the allocation fails.
 */
void*
countingMalloc(std::size_t size, char const*, int)
{
    if (size == 0)
        return nullptr;
    ++gAllocations;
    if (shouldFail())
        return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): OpenSSL needs malloc-compatible memory.
    return std::malloc(size);
}

/**
 * @brief Resize memory for OpenSSL and count the call.
 *
 * As the OpenSSL default does, a new size of 0 bytes frees the memory and returns null. Such a
 * request is not counted and cannot fail.
 *
 * @param ptr The memory to resize. May be null.
 * @param size The new number of bytes.
 * @return The memory, or null if size is 0 or the allocation fails.
 */
void*
countingRealloc(void* ptr, std::size_t size, char const*, int)
{
    if (size == 0)
    {
        // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): OpenSSL needs malloc-compatible memory.
        std::free(ptr);
        return nullptr;
    }
    ++gAllocations;
    if (shouldFail())
        return nullptr;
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
// initializers of a static libxrpl, which hash and so allocate in OpenSSL. The initializers
// of a shared libxrpl run before all initializers of the test binary, so the installation
// fails in that build.
__attribute__((init_priority(101))) InstallAllocCounter const kInstallAllocCounter;
#endif

}  // namespace

bool
allocCounterInstalled()
{
#ifdef __linux__
    return kInstallAllocCounter.installed;
#else
    return false;
#endif
}

std::uint64_t
allocCount()
{
    return gAllocations.load();
}

ScopedAllocFailure::ScopedAllocFailure(std::uint64_t skip, std::uint64_t count)
{
    gSkip = skip;
    gFail = count;
}

ScopedAllocFailure::~ScopedAllocFailure()
{
    gSkip = 0;
    gFail = 0;
}

}  // namespace test
