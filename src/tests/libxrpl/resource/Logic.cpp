#include <xrpl/resource/detail/Logic.h>

#include <xrpl/basics/chrono.h>
#include <xrpl/basics/random.h>
#include <xrpl/beast/insight/NullCollector.h>
#include <xrpl/beast/net/IPAddressV4.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Disposition.h>
#include <xrpl/resource/Gossip.h>
#include <xrpl/resource/detail/Tuning.h>

#include <boost/utility/base_from_member.hpp>

#include <gtest/gtest.h>
#include <helpers/TestSink.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ranges>
#include <string>
#include <utility>

namespace xrpl::resource {

class ResourceManagerTest : public ::testing::Test
{
protected:
    beast::Journal const j_{TestSink::instance()};

    class TestLogic : private boost::base_from_member<TestStopwatch>, public Logic
    {
    private:
        using ClockType = boost::base_from_member<TestStopwatch>;

    public:
        explicit TestLogic(beast::Journal journal)
            : Logic(beast::insight::NullCollector::make(), member, journal)
        {
        }

        void
        advance()
        {
            ++member;
        }

        TestStopwatch&
        clock()
        {
            return member;
        }
    };

    //--------------------------------------------------------------------------

    static Gossip
    makeGossip()
    {
        Gossip gossip;
        std::uint8_t const v(10 + randInt(9));
        std::uint8_t const n(10 + randInt(9));
        gossip.items.reserve(n);
        for (std::uint8_t i = 0; i < n; ++i)
        {
            Gossip::Item item;
            item.balance = 100 + randInt(499);
            beast::ip::AddressV4::bytes_type const d = {
                {
                    192,
                    0,
                    2,
                    static_cast<std::uint8_t>(v + i),
                },
            };
            item.address = beast::ip::Endpoint{beast::ip::AddressV4{d}};
            gossip.items.push_back(std::move(item));
        }
        return gossip;
    }
};

TEST_F(ResourceManagerTest, limited_warn_drop)
{
    TestLogic logic{j_};

    Charge const fee{kDropThreshold + 1};
    beast::ip::Endpoint const addr{beast::ip::Endpoint::fromString("192.0.2.2")};

    {
        Consumer c{logic.newInboundEndpoint(addr)};

        // Create load until we get a warning
        auto n = 10000;
        auto warned = false;

        while (--n >= 0)
        {
            if (c.charge(fee) == Disposition::Warn)
            {
                warned = true;
                break;
            }
            logic.advance();
        }

        ASSERT_TRUE(warned) << "Loop count exceeded without warning";

        // Create load until we get dropped
        bool dropped = false;
        while (--n >= 0)
        {
            if (c.charge(fee) == Disposition::Drop)
            {
                dropped = true;
                // Disconnect abusive Consumer
                EXPECT_TRUE(c.disconnect(j_));
                break;
            }
            logic.advance();
        }

        ASSERT_TRUE(dropped) << "Loop count exceeded without dropping";
    }

    // Make sure the consumer is on the blacklist for a while.
    {
        Consumer const c{logic.newInboundEndpoint(addr)};
        logic.periodicActivity();
        EXPECT_EQ(c.disposition(), Disposition::Drop) << "Dropped consumer not put on blacklist";
    }

    // Makes sure the Consumer is eventually removed from blacklist
    bool readmitted = false;
    {
        using namespace std::chrono_literals;
        // Give Consumer time to become readmitted.  Should never
        // exceed expiration time.
        auto n = kSecondsUntilExpiration + 1s;
        while (--n > 0s)
        {
            logic.advance();
            logic.periodicActivity();
            Consumer const c{logic.newInboundEndpoint(addr)};
            if (c.disposition() != Disposition::Drop)
            {
                readmitted = true;
                break;
            }
        }
    }
    EXPECT_TRUE(readmitted) << "Dropped Consumer left on blacklist too long";
}

TEST_F(ResourceManagerTest, unlimited_warn_drop)
{
    TestLogic logic{j_};

    Charge const fee{kDropThreshold + 1};
    beast::ip::Endpoint const addr{beast::ip::Endpoint::fromString("192.0.2.2")};
    Consumer c{logic.newUnlimitedEndpoint(addr)};

    // Create load until we get a warning
    int n = 10000;
    bool warned = false;

    while (--n >= 0)
    {
        if (c.charge(fee) == Disposition::Warn)
        {
            warned = true;
            break;
        }
        logic.advance();
    }

    EXPECT_FALSE(warned) << "Should loop forever with no warning";
}

TEST_F(ResourceManagerTest, charges)
{
    static constexpr auto kDecayTicks = 128uz;

    TestLogic logic{j_};
    Charge const fee{1000};

    {
        // One charge decays to zero once the clock passes four decay windows.
        beast::ip::Endpoint const address{beast::ip::Endpoint::fromString("192.0.2.1")};
        Consumer c{logic.newInboundEndpoint(address)};
        c.charge(fee);
        int previous = c.balance();
        EXPECT_GT(previous, 0);
        for (auto tick = 0uz; tick < kDecayTicks; ++tick)
        {
            logic.advance();
            int const current = c.balance();
            EXPECT_LE(current, previous) << "tick " << tick;
            previous = current;
        }
        EXPECT_EQ(c.balance(), 0);
    }

    {
        // A steady charge rate converges, so the balance grows but stays bounded.
        beast::ip::Endpoint const address{beast::ip::Endpoint::fromString("192.0.2.2")};
        Consumer c{logic.newInboundEndpoint(address)};
        int previous = 0;
        for (auto tick = 0uz; tick < kDecayTicks; ++tick)
        {
            c.charge(fee);
            int const current = c.balance();
            EXPECT_GE(current, previous) << "tick " << tick;
            EXPECT_LE(current, static_cast<int>(fee.cost())) << "tick " << tick;
            previous = current;
            logic.advance();
        }
    }
}

TEST_F(ResourceManagerTest, imports)
{
    TestLogic logic{j_};

    // Each source gossips about distinct addresses, so every import is new.
    static constexpr auto kGossipSources = 5uz;
    std::ranges::for_each(std::views::iota(0uz, kGossipSources), [&](auto const i) {
        auto const gossip = makeGossip();
        logic.importConsumers(std::to_string(i), gossip);
        for (auto const& item : gossip.items)
        {
            Consumer c{logic.newInboundEndpoint(item.address)};
            EXPECT_GE(c.balance(), item.balance) << "source " << i;
        }
    });
}

TEST_F(ResourceManagerTest, import)
{
    TestLogic logic{j_};

    beast::ip::AddressV4::bytes_type const d = {
        {
            192,
            0,
            2,
            1,
        },
    };
    beast::ip::Endpoint const address{beast::ip::AddressV4{d}};

    auto const gossipWith = [&](int balance) {
        Gossip g;
        Gossip::Item item;
        item.balance = balance;
        item.address = address;
        g.items.push_back(std::move(item));
        return g;
    };

    logic.importConsumers("g", gossipWith(100));
    EXPECT_EQ(Consumer{logic.newInboundEndpoint(address)}.balance(), 100);

    // A second import from the same origin replaces the first one.
    logic.importConsumers("g", gossipWith(40));
    EXPECT_EQ(Consumer{logic.newInboundEndpoint(address)}.balance(), 40);

    // An import from another origin adds to it.
    logic.importConsumers("h", gossipWith(25));
    EXPECT_EQ(Consumer{logic.newInboundEndpoint(address)}.balance(), 65);
}

}  // namespace xrpl::resource
