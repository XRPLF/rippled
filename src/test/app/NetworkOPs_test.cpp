#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/seq.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/server/NetworkOPs.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::test {

class NetworkOPsLogs : public Logs
{
    using Message = std::pair<beast::Severity, std::string>;

    mutable std::mutex mutex_;
    std::vector<Message> messages_;

    class Sink : public beast::Journal::Sink
    {
        NetworkOPsLogs& owner_;

    public:
        Sink(beast::Severity threshold, NetworkOPsLogs& owner)
            : beast::Journal::Sink(threshold, false), owner_(owner)
        {
        }

        void
        threshold(beast::Severity) override
        {
        }

        void
        write(beast::Severity level, std::string const& text) override
        {
            std::scoped_lock const lock(owner_.mutex_);
            owner_.messages_.emplace_back(level, text);
        }

        void
        writeAlways(beast::Severity level, std::string const& text) override
        {
            write(level, text);
        }
    };

public:
    NetworkOPsLogs() : Logs(beast::Severity::Info)
    {
    }

    std::unique_ptr<beast::Journal::Sink>
    makeSink(std::string const& partition, beast::Severity) override
    {
        auto const threshold =
            partition == "NetworkOPs" ? beast::Severity::Info : beast::Severity::Disabled;
        return std::make_unique<Sink>(threshold, *this);
    }

    void
    clear()
    {
        std::scoped_lock const lock(mutex_);
        messages_.clear();
    }

    [[nodiscard]] std::vector<Message>
    messages() const
    {
        std::scoped_lock const lock(mutex_);
        return messages_;
    }
};

class NetworkOPs_test : public beast::unit_test::Suite
{
public:
    void
    run() override
    {
        testAllBadHeldTransactions();
        testServerStateChangeLogging();
        testStaleLedgerModeChangeLogging();
    }

    void
    testServerStateChangeLogging()
    {
        testcase("Server state change logging");

        auto logs = std::make_unique<NetworkOPsLogs>();
        auto* const capturedLogs = logs.get();
        using namespace jtx;
        Env env{*this, envconfig(), std::move(logs), beast::Severity::All};

        auto& netOPs = env.app().getOPs();
        netOPs.setMode(OperatingMode::DISCONNECTED, "setup");
        capturedLogs->clear();

        netOPs.setMode(OperatingMode::FULL, "upgrade reason");
        netOPs.setMode(OperatingMode::DISCONNECTED, "downgrade reason");
        auto const beforeNoOp = capturedLogs->messages();
        netOPs.setMode(OperatingMode::DISCONNECTED, "no-op reason");
        auto const afterNoOp = capturedLogs->messages();

        auto const countTransitions =
            [](auto const& messages, beast::Severity severity, std::string_view reason) {
                return std::count_if(messages.begin(), messages.end(), [&](auto const& message) {
                    return message.first == severity && message.second.contains("STATE->") &&
                        message.second.contains(reason);
                });
            };
        auto const countTransitionMessages = [](auto const& messages) {
            return std::count_if(messages.begin(), messages.end(), [](auto const& message) {
                return message.second.contains("STATE->");
            });
        };

        BEAST_EXPECT(countTransitions(beforeNoOp, beast::Severity::Info, "upgrade reason") == 1);
        BEAST_EXPECT(
            countTransitions(beforeNoOp, beast::Severity::Warning, "downgrade reason") == 1);
        BEAST_EXPECT(countTransitionMessages(afterNoOp) == countTransitionMessages(beforeNoOp));
    }

    void
    testStaleLedgerModeChangeLogging()
    {
        using namespace std::chrono_literals;
        testcase("Stale ledger mode change logging");

        auto logs = std::make_unique<NetworkOPsLogs>();
        auto* const capturedLogs = logs.get();
        using namespace jtx;
        Env env{*this, envconfig(), std::move(logs), beast::Severity::All};

        BEAST_EXPECT(env.close());

        auto& netOPs = env.app().getOPs();
        netOPs.setMode(OperatingMode::SYNCING, "fresh ledger");
        BEAST_EXPECT(netOPs.getOperatingMode() == OperatingMode::SYNCING);

        capturedLogs->clear();
        env.timeKeeper().set(env.now() + 61s);
        netOPs.setMode(OperatingMode::SYNCING, "stale ledger reason");

        auto const messages = capturedLogs->messages();
        BEAST_EXPECT(netOPs.getOperatingMode() == OperatingMode::CONNECTED);
        BEAST_EXPECT(std::any_of(messages.begin(), messages.end(), [](auto const& message) {
            return message.first == beast::Severity::Warning &&
                message.second.contains("STATE->connected") &&
                message.second.contains("stale ledger reason") &&
                message.second.contains("validated ledger age") &&
                message.second.contains(">= 1min");
        }));
    }

    void
    testAllBadHeldTransactions()
    {
        // All transactions are already marked as SF_BAD, and we should be able
        // to handle the case properly without an assertion failure
        testcase("No valid transactions in batch");

        std::string logs;

        {
            using namespace jtx;
            auto const alice = Account{"alice"};
            Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::All};
            env.fund(XRP(1000), alice);
            env.close();

            // Held, so the next close replays a set containing only this transaction.
            auto const jtx = env.jt(ticket::create(alice, 1), Seq(env.seq(alice) + 1), Fee(10));
            auto const transactionId = jtx.stx->getTransactionID();

            env(jtx, Ter(terPRE_SEQ));

            env.app().getHashRouter().setFlags(transactionId, HashRouterFlags::BAD);

            env.close();
        }

        BEAST_EXPECT(logs.contains("No transaction to process!"));
    }
};

BEAST_DEFINE_TESTSUITE(NetworkOPs, app, xrpl);

}  // namespace xrpl::test
