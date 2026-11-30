// MODULES: ../impl/chrono_io.cpp

#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/beast/clock/manual_clock.h>
#include <xrpl/beast/unit_test/suite.h>

#include <chrono>
#include <string>
#include <thread>

namespace beast {

class abstract_clock_test : public unit_test::Suite
{
public:
    template <class Clock>
    void
    test(std::string name, AbstractClock<Clock>& c)
    {
        testcase(name);

        auto const t1(c.now());
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        auto const t2(c.now());

        BEAST_EXPECT(t2 > t1);
    }

    void
    testManual()
    {
        testcase("manual");

        using ClockType = ManualClock<std::chrono::steady_clock>;
        ClockType c;

        BEAST_EXPECT(c.now().time_since_epoch().count() == 0);
        c.set(ClockType::time_point(std::chrono::seconds(1)));
        BEAST_EXPECT(c.now().time_since_epoch() == std::chrono::seconds(1));
        c.set(ClockType::time_point(std::chrono::seconds(2)));
        BEAST_EXPECT(c.now().time_since_epoch() == std::chrono::seconds(2));
        ++c;
        BEAST_EXPECT(c.now().time_since_epoch() == std::chrono::seconds(3));
    }

    void
    run() override
    {
        test("steady_clock", getAbstractClock<std::chrono::steady_clock>());
        test("system_clock", getAbstractClock<std::chrono::system_clock>());
        test("high_resolution_clock", getAbstractClock<std::chrono::high_resolution_clock>());

        testManual();
    }
};

BEAST_DEFINE_TESTSUITE(abstract_clock, beast, beast);

}  // namespace beast
