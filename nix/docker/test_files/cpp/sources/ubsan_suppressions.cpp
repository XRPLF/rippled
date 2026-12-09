#include <limits>
#include <print>

// UBSan reads both hooks at startup.
extern "C" char const*
__ubsan_default_options()
{
    return "halt_on_error=1";
}

extern "C" char const*
__ubsan_default_suppressions()
{
    return "signed-integer-overflow:ubsan_suppressions.cpp\n";
}

int
main()
{
    int const maxInt = std::numeric_limits<int>::max();
    int const volatile one = 1;
    std::println("Suppressed overflow: {}", maxInt + one);
    return 0;
}
