#include <limits>
#include <print>

int
main()
{
    int const maxInt = std::numeric_limits<int>::max();
    int const volatile one = 1;
    std::println("Current max: {}", maxInt);
    int const overflowed = maxInt + one;
    std::println("Overflowed result: {}", overflowed);
    return 0;
}
