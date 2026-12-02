#include <expected.h>

extern "C" int
report(char const* label);

#define STRINGIFY_IMPL(x) #x
#define STRINGIFY(x) STRINGIFY_IMPL(x)

int
main()
{
#ifdef SANITIZERS
    return report(STRINGIFY(SANITIZERS));
#else
    return report("plain");
#endif
}
