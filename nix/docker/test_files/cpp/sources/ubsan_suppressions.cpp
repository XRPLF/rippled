#include <iostream>
#include <limits>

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
    int maxInt = std::numeric_limits<int>::max();
    int volatile one = 1;
    std::cout << "Suppressed overflow: " << maxInt + one << std::endl;
    return 0;
}
