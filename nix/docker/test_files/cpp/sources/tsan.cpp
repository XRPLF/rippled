#include <print>
#include <thread>

static int kCounter = 0;

void
increment()
{
    for (int i = 0; i < 100'000; ++i)
    {
        ++kCounter;
    }
}

int
main()
{
    std::thread t1(increment);
    std::thread t2(increment);

    t1.join();
    t2.join();

    std::println("Final counter value: {}", kCounter);
    return 0;
}
