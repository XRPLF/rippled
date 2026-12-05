// MemorySanitizer check of the instrumented libc++ in the Nix CI images.
//
// The program first uses code compiled into libc++.a: number formatting,
// exceptions (from libc++abi) and std::stoi. A false report there stops the
// process before it prints kLibraryUsePassed. It then branches on a value that
// was never written, which MemorySanitizer must report. run-binaries.sh
// expects both.

#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

constexpr int kNumber = 99;
constexpr std::string_view kPrefix = "word-";
// kPrefix followed by kNumber, as std::ostringstream must format it.
constexpr std::string_view kExpected = "word-99";
constexpr std::string_view kLibraryUsePassed = "libc++ use passed";
constexpr std::size_t kNumValues = 5;

/**
 * Format a number after kPrefix, with code that is compiled into libc++.a.
 *
 * @param number The number to format.
 * @return kPrefix followed by the number.
 */
std::string
format(int number)
{
    std::ostringstream stream;
    stream << kPrefix << number;
    return stream.str();
}

/**
 * Throw and catch an exception, which uses libc++abi.
 *
 * @param message The message of the exception.
 * @return The message that the caught exception carries.
 */
std::string
roundTripThroughException(std::string const& message)
{
    try
    {
        throw std::runtime_error(message);
    }
    catch (std::runtime_error const& e)
    {
        return e.what();
    }
}

/**
 * Read one value and compare it with zero.
 *
 * @param values The values to read from.
 * @param index The index of the value to read.
 * @return True if the value is positive.
 * @note Volatile and not inlined, so that the compiler keeps the read.
 */
[[gnu::noinline]] bool
isPositive(int const volatile* values, std::size_t index)
{
    return values[index] > 0;
}

}  // namespace

int
main()
{
    std::string const text = format(kNumber);
    if (text != kExpected)
    {
        return EXIT_FAILURE;
    }
    if (roundTripThroughException(text) != text)
    {
        return EXIT_FAILURE;
    }
    if (std::stoi(text.substr(kPrefix.size())) != kNumber)
    {
        return EXIT_FAILURE;
    }
    // Flushed, so that the line is out before the report stops the process.
    std::cout << kLibraryUsePassed << std::endl;

    // The deliberate defect: the values are never written.
    int const* values = new int[kNumValues];
    if (isPositive(values, kNumValues / 2))
    {
        std::cout << "The value is positive." << std::endl;
    }
    delete[] values;

    return EXIT_SUCCESS;
}
