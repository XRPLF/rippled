// MemorySanitizer check of the instrumented libc++ in the Nix CI images.
//
// It uses code compiled into libc++.a: number formatting, exceptions (from
// libc++abi) and std::stoi. So it proves that clang++ builds, statically links
// and runs an MSan program against that libc++, with no report.
//
// The formatting step branches on bytes that compiled libc++ code wrote. An
// uninstrumented libc++ can make MSan report use-of-uninitialized-value there.
// That is not certain, because MSan's interceptors (memcpy, snprintf, ...)
// update the shadow of some of those bytes.
//
// check-msan-libcxx.sh defines MSAN_LIBCXX_PASS_MARKER. A clean run prints it
// and exits with EXIT_SUCCESS.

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
constexpr std::string_view kPassMarker = MSAN_LIBCXX_PASS_MARKER;

std::string
format(int number)
{
    std::ostringstream stream;
    stream << kPrefix << number;
    return stream.str();
}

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
    std::cout << kPassMarker << std::endl;
    return EXIT_SUCCESS;
}
