#include <test/app/AcquireTestHelpers.h>
#include <test/app/ThrowingNodeStore.h>
#include <test/jtx/Env.h>

#include <xrpld/app/main/Application.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/protocol/digest.h>

#include <chrono>
#include <cstddef>
#include <exception>
#include <thread>

namespace xrpl::test {

struct NodeStoreReadFailure_test : public beast::unit_test::Suite
{
    /**
     * @brief Read one record that is not in the store.
     *
     * @param env The environment to run in.
     * @param index Selects the key. Different indexes give different keys.
     * @return Whether the read threw.
     */
    static bool
    readThrows(jtx::Env& env, std::size_t index)
    {
        try
        {
            env.app().getNodeStore().fetchNodeObject(sha512Half(index));
        }
        catch (std::exception const&)
        {
            return true;
        }
        return false;
    }

    void
    testPersistentFailureStopsServer()
    {
        testcase("Reads of many different records that keep failing stop the server");

        // Declared before the Env, which reads through it until the Env is gone.
        ThrowingNodeStore store;
        jtx::Env env{*this, store.makeConfig()};

        BEAST_EXPECT(!env.app().isStopping());

        store.arm(true);
        for (auto i = 0uz; i < node_store::Database::kMaxFailedReadKeys; ++i)
            BEAST_EXPECT(readThrows(env, i));

        // The reads must stay unhealthy for 10 seconds of ticks before the server stops.
        auto const start = std::chrono::steady_clock::now();
        BEAST_EXPECT(waitFor([&env] { return env.app().isStopping(); }, std::chrono::seconds{15}));
        BEAST_EXPECT(std::chrono::steady_clock::now() - start >= std::chrono::seconds{8});
    }

    void
    testShortBurstDoesNotStopServer()
    {
        testcase("A short burst of failing reads does not stop the server");

        ThrowingNodeStore store;
        jtx::Env env{*this, store.makeConfig()};

        store.arm(true);
        for (auto i = 0uz; i < node_store::Database::kMaxFailedReadKeys; ++i)
            BEAST_EXPECT(readThrows(env, i));
        store.arm(false);

        // The server checks once each second, so it sees the failures at least once. The read that
        // works then clears them, long before the server would stop.
        std::this_thread::sleep_for(std::chrono::seconds{2});
        BEAST_EXPECT(!env.app().isStopping());
        BEAST_EXPECT(!readThrows(env, 1000));
        BEAST_EXPECT(env.app().getNodeStore().readsHealthy());

        std::this_thread::sleep_for(std::chrono::seconds{3});
        BEAST_EXPECT(!env.app().isStopping());
    }

    void
    testReadThatWorksKeepsServerRunning()
    {
        testcase("A read that works resets the failures and the server keeps running");

        ThrowingNodeStore store;
        jtx::Env env{*this, store.makeConfig()};

        // Well below the limit, so that a read of a background job cannot reach it.
        store.arm(true);
        for (auto i = 0uz; i < node_store::Database::kMaxFailedReadKeys / 2; ++i)
            BEAST_EXPECT(readThrows(env, i));
        store.arm(false);
        BEAST_EXPECT(!readThrows(env, 1000));
        store.arm(true);
        for (auto i = 0uz; i < node_store::Database::kMaxFailedReadKeys / 2; ++i)
            BEAST_EXPECT(readThrows(env, 2000 + i));
        store.arm(false);

        // The server checks once each second, so this covers several checks.
        std::this_thread::sleep_for(std::chrono::seconds{3});
        BEAST_EXPECT(!env.app().isStopping());
    }

    void
    run() override
    {
        testPersistentFailureStopsServer();
        testShortBurstDoesNotStopServer();
        testReadThatWorksKeepsServerRunning();
    }
};

BEAST_DEFINE_TESTSUITE(NodeStoreReadFailure, app, xrpl);

}  // namespace xrpl::test
