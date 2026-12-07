#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/PeerStub.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/manifest.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>

#include <xrpld/app/ledger/BuildLedger.h>
#include <xrpld/app/ledger/InboundLedger.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerReplay.h>
#include <xrpld/app/ledger/LedgerReplayTask.h>
#include <xrpld/app/ledger/LedgerReplayer.h>
#include <xrpld/app/ledger/detail/LedgerDeltaAcquire.h>
#include <xrpld/app/ledger/detail/LedgerReplayMsgHandler.h>
#include <xrpld/app/ledger/detail/SkipListAcquire.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerSet.h>
#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/net/IPAddress.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/shamap/SHAMapItem.h>

#include <boost/asio/ip/address.hpp>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace xrpl::test {

struct LedgerReplay_test : public beast::unit_test::Suite
{
    void
    testReplayLedger()
    {
        testcase("Replay ledger");

        using namespace jtx;

        // Build a ledger normally
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        Env env(*this);
        env.fund(XRP(100000), alice, bob);
        env.close();

        LedgerMaster& ledgerMaster = env.app().getLedgerMaster();
        auto const lastClosed = ledgerMaster.getClosedLedger();
        auto const lastClosedParent = ledgerMaster.getLedgerByHash(lastClosed->header().parentHash);

        auto const replayed = buildLedger(
            LedgerReplay(lastClosedParent, lastClosed), TapNone, env.app(), env.journal);

        BEAST_EXPECT(replayed->header().hash == lastClosed->header().hash);
    }

    void
    testReplayBatchLedger()
    {
        testcase("Replay ledger with batch transactions");

        using namespace jtx;

        Env env(*this, testableAmendments());

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        env.fund(XRP(100000), alice, bob);
        env.close();

        auto const seq = env.seq(alice);
        auto const batchFee = batch::calcBatchFee(env, 0, 2);
        env(batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(pay(alice, bob, XRP(1)), seq + 1),
            batch::Inner(pay(alice, bob, XRP(2)), seq + 2),
            Ter(tesSUCCESS));
        env.close();

        LedgerMaster& ledgerMaster = env.app().getLedgerMaster();
        auto const lastClosed = ledgerMaster.getClosedLedger();
        auto const lastClosedParent = ledgerMaster.getLedgerByHash(lastClosed->header().parentHash);

        auto const replayed = buildLedger(
            LedgerReplay(lastClosedParent, lastClosed), TapNone, env.app(), env.journal);

        BEAST_EXPECT(replayed->header().hash == lastClosed->header().hash);
    }

    void
    run() override
    {
        testReplayLedger();
        testReplayBatchLedger();
    }
};

enum class InboundLedgersBehavior {
    Good,
    DropAll,
    // Provides no ledger until kLateDelay after its construction.
    Late,
};

// More than the kSubTaskMaxTimeouts + 1 timeouts of kSubTaskTimeout after which a
// LedgerDeltaAcquire fails.
constexpr auto kLateDelay = std::chrono::seconds{3};

/**
 * Simulate a network InboundLedgers.
 * Depending on the configured InboundLedgersBehavior,
 * it either provides the ledger or not
 */
class MagicInboundLedgers : public InboundLedgers
{
public:
    MagicInboundLedgers(
        LedgerMaster& ledgerSource,
        LedgerMaster& ledgerSink,
        InboundLedgersBehavior bhvr)
        : ledgerSource(ledgerSource), ledgerSink(ledgerSink), bhvr(bhvr)
    {
    }
    ~MagicInboundLedgers() override = default;

    std::shared_ptr<Ledger const>
    acquire(UInt256 const& hash, std::uint32_t seq, InboundLedger::Reason) override
    {
        if (bhvr == InboundLedgersBehavior::DropAll)
            return {};
        if (bhvr == InboundLedgersBehavior::Late &&
            std::chrono::steady_clock::now() - created < kLateDelay)
            return {};
        if (auto l = ledgerSource.getLedgerByHash(hash); l)
        {
            ledgerSink.storeLedger(l);
            return l;
        }

        return {};
    }

    void
    acquireAsync(UInt256 const& hash, std::uint32_t seq, InboundLedger::Reason reason) override
    {
    }

    std::shared_ptr<InboundLedger>
    find(LedgerHash const& hash) override
    {
        return {};
    }

    bool
    gotLedgerData(
        LedgerHash const& ledgerHash,
        std::shared_ptr<Peer>,
        std::shared_ptr<protocol::TMLedgerData>) override
    {
        return false;
    }

    void
    gotStaleData(std::shared_ptr<protocol::TMLedgerData> packet) override
    {
    }

    void
    logFailure(UInt256 const& h, std::uint32_t seq) override
    {
    }

    bool
    isFailure(UInt256 const& h) override
    {
        return false;
    }

    void
    clearFailures() override
    {
    }

    json::Value
    getInfo() override
    {
        return {};
    }

    std::size_t
    fetchRate() override
    {
        return 0;
    }

    void
    onLedgerFetched() override
    {
    }

    void
    gotFetchPack() override
    {
    }
    void
    sweep() override
    {
    }

    void
    stop() override
    {
    }

    size_t
    cacheSize() override
    {
        return 0;
    }

    LedgerMaster& ledgerSource;
    LedgerMaster& ledgerSink;
    InboundLedgersBehavior bhvr;
    std::chrono::steady_clock::time_point const created = std::chrono::steady_clock::now();
};

enum class PeerFeature {
    LedgerReplayEnabled,
    None,
};

/**
 * Simulate a network peer.
 * Depending on the configured PeerFeature,
 * it either supports the ProtocolFeature::LedgerReplay or not
 *
 * `PeerStub` supplies the rest of the `Peer` interface as no-ops.
 */
class TestPeer : public PeerStub
{
public:
    // Arbitrary but fixed: the replay code only compares ids.
    explicit TestPeer(bool enableLedgerReplay)
        : PeerStub(1234), ledgerReplayEnabled_(enableLedgerReplay)
    {
    }

    [[nodiscard]] bool
    supportsFeature(ProtocolFeature f) const override
    {
        return f == ProtocolFeature::LedgerReplay && ledgerReplayEnabled_;
    }

    // The replay code only asks peers that already have the ledger.
    [[nodiscard]] bool
    hasLedger(UInt256 const&, std::uint32_t) const override
    {
        return true;
    }

private:
    bool ledgerReplayEnabled_;
};

enum class PeerSetBehavior {
    Good,
    DropAlternate,
    DropAll,
    DropSkipListReply,
    DropLedgerDeltaReply,
    Repeat,
    // The first ledger delta reply to each subtask has no signing fields.
    StripFirstDeltaReply,
};

namespace {

// Removes the signing fields of each transaction of a ledger delta reply.
void
stripSigningFields(protocol::TMReplayDeltaResponse& reply)
{
    for (int i = 0; i < reply.transaction_size(); ++i)
    {
        SerialIter sit(makeSlice(reply.transaction(i)));
        auto const txBlob = sit.getVL();
        auto const metaBlob = sit.getVL();
        SerialIter txSit(makeSlice(txBlob));
        Serializer stripped;
        STTx(txSit).addWithoutSigningFields(stripped);
        Serializer leaf;
        leaf.addVL(stripped.peekData());
        leaf.addVL(metaBlob);
        reply.set_transaction(i, leaf.data(), leaf.size());
    }
}

}  // namespace

/**
 * Simulate a peerSet that supplies peers to ledger replay subtasks.
 * It connects the ledger replay client side and server side message handlers.
 * Depending on the configured PeerSetBehavior,
 * it may drop or repeat some of the messages.
 */
struct TestPeerSet : public PeerSet
{
    TestPeerSet(
        LedgerReplayMsgHandler& me,
        LedgerReplayMsgHandler& other,
        PeerSetBehavior bhvr,
        bool enableLedgerReplay)
        : local(me)
        , remote(other)
        , dummyPeer(std::make_shared<TestPeer>(enableLedgerReplay))
        , behavior(bhvr)
    {
    }

    void
    addPeers(
        std::size_t limit,
        std::function<bool(std::shared_ptr<Peer> const&)> hasItem,
        std::function<void(std::shared_ptr<Peer> const&)> onPeerAdded) override
    {
        hasItem(dummyPeer);
        onPeerAdded(dummyPeer);
    }

    void
    sendRequest(
        ::google::protobuf::Message const& msg,
        protocol::MessageType type,
        std::shared_ptr<Peer> const& peer) override
    {
        if (behavior == PeerSetBehavior::DropAll)
            return;

        // Drop every other message deterministically. Alternating drops
        // still exercise the timeout/retry path while guaranteeing every
        // subtask eventually gets a reply.
        if (behavior == PeerSetBehavior::DropAlternate && sendCount++ % 2 == 0)
            return;

        switch (type)
        {
            case protocol::mtPROOF_PATH_REQ: {
                if (behavior == PeerSetBehavior::DropSkipListReply)
                    return;
                auto const request = std::make_shared<protocol::TMProofPathRequest>(
                    dynamic_cast<protocol::TMProofPathRequest const&>(msg));
                auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                    remote.processProofPathRequest(request));
                local.processProofPathResponse(reply);
                if (behavior == PeerSetBehavior::Repeat)
                    local.processProofPathResponse(reply);
                break;
            }
            case protocol::mtREPLAY_DELTA_REQ: {
                if (behavior == PeerSetBehavior::DropLedgerDeltaReply)
                    return;
                auto const request = std::make_shared<protocol::TMReplayDeltaRequest>(
                    dynamic_cast<protocol::TMReplayDeltaRequest const&>(msg));
                auto const reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                    remote.processReplayDeltaRequest(request));
                if (behavior == PeerSetBehavior::StripFirstDeltaReply && sendCount++ == 0)
                    stripSigningFields(*reply);
                local.processReplayDeltaResponse(reply);
                if (behavior == PeerSetBehavior::Repeat)
                    local.processReplayDeltaResponse(reply);
                break;
            }
            default:
                return;
        }
    }

    [[nodiscard]] std::set<Peer::ID> const&
    getPeerIds() const override
    {
        static std::set<Peer::ID> const kEmptyPeers;
        return kEmptyPeers;
    }

    LedgerReplayMsgHandler& local;
    LedgerReplayMsgHandler& remote;
    std::shared_ptr<TestPeer> dummyPeer;
    PeerSetBehavior behavior;
    std::atomic<int> sendCount{0};
};

/**
 * Build the TestPeerSet.
 */
class TestPeerSetBuilder : public PeerSetBuilder
{
public:
    TestPeerSetBuilder(
        LedgerReplayMsgHandler& me,
        LedgerReplayMsgHandler& other,
        PeerSetBehavior bhvr,
        PeerFeature peerFeature)
        : local_(me)
        , remote_(other)
        , behavior_(bhvr)
        , enableLedgerReplay_(peerFeature == PeerFeature::LedgerReplayEnabled)
    {
    }

    std::unique_ptr<PeerSet>
    build() override
    {
        return std::make_unique<TestPeerSet>(local_, remote_, behavior_, enableLedgerReplay_);
    }

private:
    LedgerReplayMsgHandler& local_;
    LedgerReplayMsgHandler& remote_;
    PeerSetBehavior behavior_;
    bool enableLedgerReplay_;
};

/**
 * Utility class for (1) creating ledgers with txns and
 * (2) providing the ledgers via the ledgerMaster
 */
struct LedgerServer
{
    struct Parameter
    {
        int initLedgers;
        int initAccounts = 10;
        int initAmount = 1'000'000;
        int numTxPerLedger = 10;
        int txAmount = 10;
        // Without WitnessSeparation by default: a ledger whose parent has it cannot be replayed.
        FeatureBitset features = jtx::testableAmendments() - featureWitnessSeparation;
    };

    LedgerServer(beast::unit_test::Suite& suite, Parameter const& p)
        : env(suite, p.features)
        , app(env.app())
        , ledgerMaster(env.app().getLedgerMaster())
        , msgHandler(env.app(), env.app().getLedgerReplayer())
        , param(p)
    {
        assert(param.initLedgers > 0);
        createAccounts(param.initAccounts);
        createLedgerHistory();
        app.getLogs().threshold(beast::Severity::Warning);
    }

    /**
     * @note close a ledger
     */
    void
    createAccounts(int newAccounts)
    {
        auto const fundedAccounts = accounts.size();
        for (int i = 0; i < newAccounts; ++i)
        {
            accounts.emplace_back("alice_" + std::to_string(fundedAccounts + i));
            env.fund(jtx::XRP(param.initAmount), accounts.back());
        }
        env.close();
    }

    /**
     * @note close a ledger
     */
    void
    sendPayments(int newTxes)
    {
        int fundedAccounts = accounts.size();
        assert(fundedAccounts >= newTxes);
        std::unordered_set<int> senders;

        // somewhat random but reproducible
        int r = ledgerMaster.getClosedLedger()->seq() * 7;
        int fromIdx = 0;
        int toIdx = 0;
        auto const updateIdx = [&] {
            assert(fundedAccounts > senders.size());
            fromIdx = (fromIdx + r) % fundedAccounts;
            while (senders.contains(fromIdx))
                fromIdx = (fromIdx + 1) % fundedAccounts;
            senders.insert(fromIdx);
            toIdx = (toIdx + (r * 2)) % fundedAccounts;
            if (toIdx == fromIdx)
                toIdx = (toIdx + 1) % fundedAccounts;
        };

        for (int i = 0; i < newTxes; ++i)
        {
            updateIdx();
            env(pay(accounts[fromIdx],
                    accounts[toIdx],
                    jtx::drops(ledgerMaster.getClosedLedger()->fees().base) +
                        jtx::XRP(param.txAmount)),
                jtx::Seq(jtx::kAutofill),
                jtx::Fee(jtx::kAutofill),
                jtx::Sig(jtx::kAutofill));
        }
        env.close();
    }

    /**
     * create ledger history
     */
    void
    createLedgerHistory()
    {
        for (int i = 0; i < param.initLedgers - 1; ++i)
        {
            sendPayments(param.numTxPerLedger);
        }
    }

    jtx::Env env;
    Application& app;
    LedgerMaster& ledgerMaster;
    LedgerReplayMsgHandler msgHandler;
    Parameter param;
    std::vector<jtx::Account> accounts;
};

enum class TaskStatus {
    Failed,
    Completed,
    NotDone,
    NotExist,
};

/**
 * Ledger replay client side.
 * It creates the LedgerReplayer which has the client side logic.
 * The client side and server side message handlers are connect via
 * the peerSet to pass the requests and responses.
 * It also has utility functions for checking task status
 */
class LedgerReplayClient
{
public:
    LedgerReplayClient(
        beast::unit_test::Suite& suite,
        LedgerServer& server,
        PeerSetBehavior behavior = PeerSetBehavior::Good,
        InboundLedgersBehavior inboundBhvr = InboundLedgersBehavior::Good,
        PeerFeature peerFeature = PeerFeature::LedgerReplayEnabled)
        : env(suite, jtx::envconfig(), nullptr, beast::Severity::Disabled)
        , app(env.app())
        , ledgerMaster(env.app().getLedgerMaster())
        , inboundLedgers(server.app.getLedgerMaster(), ledgerMaster, inboundBhvr)
        , serverMsgHandler(server.app, server.app.getLedgerReplayer())
        , clientMsgHandler(env.app(), replayer)
        , replayer(
              env.app(),
              inboundLedgers,
              std::make_unique<TestPeerSetBuilder>(
                  clientMsgHandler,
                  serverMsgHandler,
                  behavior,
                  peerFeature))
    {
    }

    void
    addLedger(std::shared_ptr<Ledger const> const& l)
    {
        ledgerMaster.storeLedger(l);
    }

    bool
    haveLedgers(UInt256 const& finishLedgerHash, int totalReplay)
    {
        UInt256 hash = finishLedgerHash;
        int i = 0;
        for (; i < totalReplay; ++i)
        {
            auto const l = ledgerMaster.getLedgerByHash(hash);
            if (!l)
                return false;
            hash = l->header().parentHash;
        }
        return true;
    }

    bool
    waitForLedgers(UInt256 const& finishLedgerHash, int totalReplay)
    {
        int const totalRound = 100;
        for (int i = 0; i < totalRound; ++i)
        {
            if (haveLedgers(finishLedgerHash, totalReplay))
                return true;
            if (i < totalRound - 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    bool
    waitForDone()
    {
        int const totalRound = 100;
        for (int i = 0; i < totalRound; ++i)
        {
            bool allDone = true;
            {
                std::unique_lock<std::mutex> const lock(replayer.mtx_);
                for (auto const& t : replayer.tasks_)
                {
                    if (!t->finished())
                    {
                        allDone = false;
                        break;
                    }
                }
            }
            if (allDone)
                return true;
            if (i < totalRound - 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    std::vector<std::shared_ptr<LedgerReplayTask>>
    getTasks()
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.tasks_;
    }

    std::shared_ptr<LedgerReplayTask>
    findTask(UInt256 const& hash, int totalReplay)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        auto const i = std::ranges::find_if(replayer.tasks_, [&](auto const& t) {
            return t->parameter_.finishHash == hash && t->parameter_.totalLedgers == totalReplay;
        });
        if (i == replayer.tasks_.end())
            return {};
        return *i;
    }

    // Whether the task has deltas and every one of them fell back to InboundLedgers.
    bool
    allDeltasFellBack(UInt256 const& hash, int totalReplay)
    {
        auto const task = findTask(hash, totalReplay);
        if (!task || task->deltas_.empty())
            return false;
        return std::ranges::all_of(
            task->deltas_, [](auto const& delta) { return delta->fallBack_; });
    }

    // Whether the task has deltas and none of them fell back to InboundLedgers.
    bool
    noDeltaFellBack(UInt256 const& hash, int totalReplay)
    {
        auto const task = findTask(hash, totalReplay);
        if (!task || task->deltas_.empty())
            return false;
        return std::ranges::none_of(
            task->deltas_, [](auto const& delta) { return delta->fallBack_; });
    }

    std::size_t
    countDeltas()
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.deltas_.size();
    }

    std::size_t
    countSkipLists()
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.skipLists_.size();
    }

    bool
    countsAsExpected(std::size_t tasks, std::size_t skipLists, std::size_t deltas)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        return replayer.tasks_.size() == tasks && replayer.skipLists_.size() == skipLists &&
            replayer.deltas_.size() == deltas;
    }

    std::shared_ptr<SkipListAcquire>
    findSkipListAcquire(UInt256 const& hash)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        auto const i = replayer.skipLists_.find(hash);
        if (i == replayer.skipLists_.end())
            return {};
        return i->second.lock();
    }

    std::shared_ptr<LedgerDeltaAcquire>
    findLedgerDeltaAcquire(UInt256 const& hash)
    {
        std::unique_lock<std::mutex> const lock(replayer.mtx_);
        auto const i = replayer.deltas_.find(hash);
        if (i == replayer.deltas_.end())
            return {};
        return i->second.lock();
    }

    template <typename T>
    TaskStatus
    taskStatus(std::shared_ptr<T> const& t)
    {
        if (t->failed_)
            return TaskStatus::Failed;
        if (t->complete_)
            return TaskStatus::Completed;
        return TaskStatus::NotDone;
    }

    bool
    asExpected(
        std::shared_ptr<LedgerReplayTask> const& task,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        if (taskStatus(task) == taskExpect)
        {
            if (taskStatus(task->skipListAcquirer_) == skiplistExpect)
            {
                if (task->deltas_.size() == deltaExpects.size())
                {
                    for (int i = 0; i < deltaExpects.size(); ++i)
                    {
                        if (taskStatus(task->deltas_[i]) != deltaExpects[i])
                            return false;
                    }
                    return true;
                }
            }
        }
        return false;
    }

    bool
    asExpected(
        UInt256 const& hash,
        int totalReplay,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        auto const t = findTask(hash, totalReplay);
        if (!t)
        {
            return taskExpect == TaskStatus::NotExist;
        }

        return asExpected(t, taskExpect, skiplistExpect, deltaExpects);
    }

    bool
    checkStatus(
        UInt256 const& hash,
        int totalReplay,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        auto const t = findTask(hash, totalReplay);
        if (!t)
        {
            return taskExpect == TaskStatus::NotExist;
        }

        return asExpected(t, taskExpect, skiplistExpect, deltaExpects);
    }

    bool
    waitAndCheckStatus(
        UInt256 const& hash,
        int totalReplay,
        TaskStatus taskExpect,
        TaskStatus skiplistExpect,
        std::vector<TaskStatus> const& deltaExpects)
    {
        if (!waitForDone())
            return false;

        return checkStatus(hash, totalReplay, taskExpect, skiplistExpect, deltaExpects);
    }

    jtx::Env env;
    Application& app;
    LedgerMaster& ledgerMaster;
    MagicInboundLedgers inboundLedgers;
    LedgerReplayMsgHandler serverMsgHandler;
    LedgerReplayMsgHandler clientMsgHandler;
    LedgerReplayer replayer;
};

using beast::Severity;
void
logAll(LedgerServer& server, LedgerReplayClient& client, beast::Severity level = Severity::Trace)
{
    server.app.getLogs().threshold(level);
    client.app.getLogs().threshold(level);
}
// logAll(net.server, net.client);

/*
 * Create a LedgerServer and a LedgerReplayClient
 */
struct NetworkOfTwo
{
    NetworkOfTwo(
        beast::unit_test::Suite& suite,
        LedgerServer::Parameter const& param,
        PeerSetBehavior behavior = PeerSetBehavior::Good,
        InboundLedgersBehavior inboundBhvr = InboundLedgersBehavior::Good,
        PeerFeature peerFeature = PeerFeature::LedgerReplayEnabled)
        : server(suite, param), client(suite, server, behavior, inboundBhvr, peerFeature)
    {
        // logAll(server, client);
    }
    LedgerServer server;
    LedgerReplayClient client;
};

/**
 * Test cases:
 * LedgerReplayer_test:
 * -- process TMProofPathRequest and TMProofPathResponse
 * -- process TMReplayDeltaRequest and TMReplayDeltaResponse
 * -- update and merge LedgerReplayTask::TaskParameter
 * -- process [ledger_replay] section in config
 * -- peer handshake
 * -- replay a range of ledgers that the local node already has
 * -- replay a range of ledgers and fallback to InboundLedgers because
 *    peers do not support ProtocolFeature::LedgerReplay
 * -- replay a range of ledgers and the network drops or repeats messages
 * -- call stop() and the tasks and subtasks are removed
 * -- process a bad skip list
 * -- process a bad ledger delta
 * -- replay ledger ranges with different overlaps
 *
 * LedgerReplayerTimeout_test:
 * -- timeouts of SkipListAcquire
 * -- timeouts of LedgerDeltaAcquire
 *
 * LedgerReplayerLong_test: (MANUAL)
 * -- call replayer.replay() 4 times to replay 1000 ledgers
 */

struct LedgerReplayer_test : public beast::unit_test::Suite
{
    void
    testProofPath()
    {
        testcase("ProofPath");
        LedgerServer server(*this, {.initLedgers = 1});
        auto const l = server.ledgerMaster.getClosedLedger();

        {
            // request, missing key
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processProofPathResponse(reply) == ReplayMsgStatus::BadData);
        }
        {
            // request, wrong hash
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            request->set_key(keylet::skip().key.data(), keylet::skip().key.size());
            UInt256 hash(1234567);
            request->set_ledgerhash(hash.data(), hash.size());
            auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(reply->has_error());
        }

        {
            // good request
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            request->set_key(keylet::skip().key.data(), keylet::skip().key.size());
            // generate response
            auto const reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(!reply->has_error());
            BEAST_EXPECT(server.msgHandler.processProofPathResponse(reply) == ReplayMsgStatus::Ok);

            {
                // bad reply: invalid hash/key sizes
                {
                    // reply with undersized ledgerhash (31 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_ledgerhash(std::string(31, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with oversized ledgerhash (33 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_ledgerhash(std::string(33, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with empty ledgerhash
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_ledgerhash(std::string());
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with undersized key (31 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_key(std::string(31, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with oversized key (33 bytes)
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_key(std::string(33, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with empty key
                    auto const bad = std::make_shared<protocol::TMProofPathResponse>(*reply);
                    bad->set_key(std::string());
                    BEAST_EXPECT(
                        server.msgHandler.processProofPathResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
            }

            {
                // bad reply
                // bad header
                std::string r(reply->ledgerheader());
                r.back()--;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processProofPathResponse(reply) ==
                    ReplayMsgStatus::Malformed);
                r.back()++;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processProofPathResponse(reply) == ReplayMsgStatus::Ok);
                // bad proof path
                reply->mutable_path()->RemoveLast();
                BEAST_EXPECT(
                    server.msgHandler.processProofPathResponse(reply) ==
                    ReplayMsgStatus::Malformed);
            }
        }
    }

    void
    testReplayDelta()
    {
        testcase("ReplayDelta");
        LedgerServer server(*this, {.initLedgers = 1});
        auto const l = server.ledgerMaster.getClosedLedger();

        {
            // request, missing hash
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            auto reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::BadData);
            // request, wrong hash
            UInt256 hash(1234567);
            request->set_ledgerhash(hash.data(), hash.size());
            reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::BadData);
        }

        {
            // good request
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            auto const reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(!reply->has_error());
            BEAST_EXPECT(
                server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::Ok);

            {
                // bad reply: invalid hash sizes
                {
                    // reply with undersized ledgerhash (31 bytes)
                    auto const bad = std::make_shared<protocol::TMReplayDeltaResponse>(*reply);
                    bad->set_ledgerhash(std::string(31, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processReplayDeltaResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with oversized ledgerhash (33 bytes)
                    auto const bad = std::make_shared<protocol::TMReplayDeltaResponse>(*reply);
                    bad->set_ledgerhash(std::string(33, '\x01'));
                    BEAST_EXPECT(
                        server.msgHandler.processReplayDeltaResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
                {
                    // reply with empty ledgerhash
                    auto const bad = std::make_shared<protocol::TMReplayDeltaResponse>(*reply);
                    bad->set_ledgerhash(std::string());
                    BEAST_EXPECT(
                        server.msgHandler.processReplayDeltaResponse(bad) ==
                        ReplayMsgStatus::Malformed);
                }
            }

            {
                // bad reply
                // bad header
                std::string r(reply->ledgerheader());
                r.back()--;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processReplayDeltaResponse(reply) ==
                    ReplayMsgStatus::Malformed);
                r.back()++;
                reply->set_ledgerheader(r);
                BEAST_EXPECT(
                    server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::Ok);
                // bad txns
                reply->mutable_transaction()->RemoveLast();
                BEAST_EXPECT(
                    server.msgHandler.processReplayDeltaResponse(reply) ==
                    ReplayMsgStatus::Malformed);
            }
        }
    }

    void
    testTruncatedHeader()
    {
        testcase("TruncatedLedgerHeader");
        LedgerServer server(*this, {.initLedgers = 1});
        auto const l = server.ledgerMaster.getClosedLedger();

        auto const runNoThrow = [this](auto fn, char const* what) {
            try
            {
                BEAST_EXPECT(fn() == ReplayMsgStatus::Malformed);
            }
            catch (std::exception const& e)
            {
                fail(
                    std::format("processor threw on truncated header ({}): {}", what, e.what()),
                    __FILE__,
                    __LINE__);
            }
            catch (...)
            {
                fail(
                    std::format("processor threw unknown exception ({}) on truncated header", what),
                    __FILE__,
                    __LINE__);
            }
        };

        {
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            auto reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(!reply->has_error());

            reply->set_ledgerheader(std::string(1, '\x00'));
            runNoThrow(
                [&] { return server.msgHandler.processReplayDeltaResponse(reply); }, "ReplayDelta");
        }

        {
            auto const request = std::make_shared<protocol::TMProofPathRequest>();
            request->set_ledgerhash(l->header().hash.data(), l->header().hash.size());
            request->set_type(protocol::TMLedgerMapType::lmACCOUNT_STATE);
            request->set_key(keylet::skip().key.data(), keylet::skip().key.size());
            auto reply = std::make_shared<protocol::TMProofPathResponse>(
                server.msgHandler.processProofPathRequest(request));
            BEAST_EXPECT(!reply->has_error());

            reply->set_ledgerheader(std::string(1, '\x00'));
            runNoThrow(
                [&] { return server.msgHandler.processProofPathResponse(reply); }, "ProofPath");
        }
    }

    void
    testTaskParameter()
    {
        testcase("TaskParameter");

        auto const makeSkipList = [](int count) -> std::vector<UInt256> {
            std::vector<UInt256> sList;
            sList.reserve(count);
            for (int i = 0; i < count; ++i)
                sList.emplace_back(i);
            return sList;
        };

        LedgerReplayTask::TaskParameter tp10(InboundLedger::Reason::GENERIC, UInt256(10), 10);
        BEAST_EXPECT(!tp10.update(UInt256(777), 5, makeSkipList(10)));
        BEAST_EXPECT(!tp10.update(UInt256(10), 5, makeSkipList(8)));
        BEAST_EXPECT(tp10.update(UInt256(10), 10, makeSkipList(10)));

        // can merge to self
        BEAST_EXPECT(tp10.canMergeInto(tp10));

        // smaller task
        LedgerReplayTask::TaskParameter tp9(InboundLedger::Reason::GENERIC, UInt256(9), 9);

        BEAST_EXPECT(tp9.canMergeInto(tp10));
        BEAST_EXPECT(!tp10.canMergeInto(tp9));

        tp9.totalLedgers++;
        BEAST_EXPECT(!tp9.canMergeInto(tp10));
        tp9.totalLedgers--;
        BEAST_EXPECT(tp9.canMergeInto(tp10));

        tp9.reason = InboundLedger::Reason::CONSENSUS;
        BEAST_EXPECT(!tp9.canMergeInto(tp10));
        tp9.reason = InboundLedger::Reason::GENERIC;
        BEAST_EXPECT(tp9.canMergeInto(tp10));

        tp9.finishHash = UInt256(1234);
        BEAST_EXPECT(!tp9.canMergeInto(tp10));
        tp9.finishHash = UInt256(9);
        BEAST_EXPECT(tp9.canMergeInto(tp10));

        // larger task
        LedgerReplayTask::TaskParameter tp20(InboundLedger::Reason::GENERIC, UInt256(20), 20);
        BEAST_EXPECT(tp20.update(UInt256(20), 20, makeSkipList(20)));
        BEAST_EXPECT(tp10.canMergeInto(tp20));
        BEAST_EXPECT(tp9.canMergeInto(tp20));
        BEAST_EXPECT(!tp20.canMergeInto(tp10));
        BEAST_EXPECT(!tp20.canMergeInto(tp9));
    }

    void
    testConfig()
    {
        testcase("config test");
        {
            Config const c;
            BEAST_EXPECT(c.ledgerReplay == false);
        }

        {
            Config c;
            std::string const toLoad(R"xrpldConfig(
[ledger_replay]
1
)xrpldConfig");
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.ledgerReplay == true);
        }

        {
            Config c;
            std::string const toLoad = R"xrpldConfig(
[ledger_replay]
0
)xrpldConfig";
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.ledgerReplay == false);
        }
    }

    void
    testHandshake()
    {
        testcase("handshake test");
        auto const handshake = [&](bool client, bool server, bool expecting) -> bool {
            auto request = xrpl::makeRequest(true, false, client, false, false);
            HttpRequestType httpRequest;
            httpRequest.version(request.version());
            httpRequest.base() = request.base();
            bool const serverResult = peerFeatureEnabled(httpRequest, kFeatureLedgerReplay, server);
            if (serverResult != expecting)
                return false;

            beast::ip::Address const addr = boost::asio::ip::make_address("172.1.1.100");
            jtx::Env serverEnv(*this);
            serverEnv.app().config().ledgerReplay = server;
            auto const httpResp = xrpl::makeResponse(
                true, httpRequest, addr, addr, UInt256{1}, 1, {1, 0}, serverEnv.app());
            auto const clientResult = peerFeatureEnabled(httpResp, kFeatureLedgerReplay, client);
            return clientResult == expecting;
        };

        BEAST_EXPECT(handshake(false, false, false));
        BEAST_EXPECT(handshake(false, true, false));
        BEAST_EXPECT(handshake(true, false, false));
        BEAST_EXPECT(handshake(true, true, true));
    }

    void
    testAllLocal(int totalReplay)
    {
        testcase("local node has all the ledgers");
        auto const psBhvr = PeerSetBehavior::DropAll;
        auto const ilBhvr = InboundLedgersBehavior::DropAll;
        auto const peerFeature = PeerFeature::None;

        NetworkOfTwo net(*this, {.initLedgers = totalReplay + 1}, psBhvr, ilBhvr, peerFeature);

        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        for (int i = 0; i < totalReplay; ++i)
        {
            BEAST_EXPECT(l);
            if (l)
            {
                net.client.ledgerMaster.storeLedger(l);
                l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
            }
            else
            {
                break;
            }
        }

        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testAllInboundLedgers(int totalReplay)
    {
        testcase("all the ledgers from InboundLedgers");
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::None);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));

        // sweep() cleans up skipLists_ and deltas_ by removing entries whose
        // weak_ptr can no longer be locked. Those weak_ptrs expire only when the
        // last shared_ptr holder releases the sub-task. The sole owner is the
        // LedgerReplayTask, but a JobQueue worker thread may still hold a
        // temporary shared_ptr to a sub-task (from wptr.lock()) while executing
        // the timer job that drove the task to completion. If sweep() runs before
        // that thread unwinds, the weak_ptr is still lockable and the map entry
        // is not removed. We retry until the worker thread finishes.
        auto const waitForSweep = [&net] {
            for (auto numAttempts = 0; numAttempts < 20; ++numAttempts)
            {
                net.client.replayer.sweep();
                if (net.client.countsAsExpected(0, 0, 0))
                {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            return false;
        };
        BEAST_EXPECT(waitForSweep());
    }

    void
    testPeerSetBehavior(PeerSetBehavior peerSetBehavior, int totalReplay = 4)
    {
        switch (peerSetBehavior)
        {
            case PeerSetBehavior::Good:
                testcase("good network");
                break;
            case PeerSetBehavior::DropAlternate:
                testcase("network drops 50% messages");
                break;
            case PeerSetBehavior::Repeat:
                testcase("network repeats all messages");
                break;
            default:
                return;
        }

        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            peerSetBehavior,
            InboundLedgersBehavior::DropAll,
            PeerFeature::LedgerReplayEnabled);

        // feed client with start ledger since InboundLedgers drops all
        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        for (int i = 0; i < totalReplay - 1; ++i)
        {
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        }
        net.client.ledgerMaster.storeLedger(l);

        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testWitnessSeparation(int totalReplay = 4)
    {
        testcase("WitnessSeparation ledgers acquired from InboundLedgers");
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1, .features = jtx::testableAmendments()},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        // A ledger whose only transaction is a SetManifest, inside the replayed range.
        auto& env = net.server.env;
        jtx::Account const master{"replayMaster", KeyType::Ed25519};
        jtx::Account const ephemeral{"replayEphemeral", KeyType::Ed25519};
        env.fund(jtx::XRP(1'000), master);
        env.close();
        auto const result = jtx::submitManifest(env, jtx::makeManifest(master, ephemeral, 1));
        BEAST_EXPECTS(
            result[jss::engine_result] == "tesSUCCESS", result[jss::engine_result].asString());
        env.close();
        {
            auto const manifestLedger = net.server.ledgerMaster.getClosedLedger();
            std::size_t count = 0;
            for (auto const& [tx, meta] : manifestLedger->txs)
            {
                ++count;
                BEAST_EXPECT(tx->getTxnType() == ttMANIFEST_SET);
                BEAST_EXPECT(!tx->isFieldPresent(sfTxnSignature));
                BEAST_EXPECT(signaturesOmitted(*tx));
            }
            BEAST_EXPECTS(count == 1, std::to_string(count));
        }
        net.server.sendPayments(net.server.param.numTxPerLedger);

        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;

        {
            // A stripped delta whose parent has WitnessSeparation is not charged.
            auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
            request->set_ledgerhash(finalHash.data(), finalHash.size());
            auto const reply = std::make_shared<protocol::TMReplayDeltaResponse>(
                net.server.msgHandler.processReplayDeltaRequest(request));
            BEAST_EXPECT(!reply->has_error());
            BEAST_EXPECT(reply->transaction_size() > 0);
            BEAST_EXPECT(
                net.server.msgHandler.processReplayDeltaResponse(reply) == ReplayMsgStatus::Ok);
        }

        for (int i = 0; i < totalReplay - 1; ++i)
        {
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        }
        net.client.ledgerMaster.storeLedger(l);

        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        // Every delta fell back to InboundLedgers instead of replaying the stripped leaves.
        BEAST_EXPECT(net.client.allDeltasFellBack(finalHash, totalReplay));

        auto const last = net.client.ledgerMaster.getLedgerByHash(finalHash);
        if (BEAST_EXPECT(last))
        {
            BEAST_EXPECT(last->header().hash == finalHash);
            BEAST_EXPECT(
                last->header().txHash ==
                net.server.ledgerMaster.getLedgerByHash(finalHash)->header().txHash);
        }
    }

    void
    testStrippedDeltaRefused(int totalReplay = 4)
    {
        testcase("A stripped delta of a ledger whose parent lacks WitnessSeparation is refused");
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        std::shared_ptr<Ledger const> child;
        for (int i = 0; i < totalReplay - 1; ++i)
        {
            child = l;
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        }
        net.client.ledgerMaster.storeLedger(l);
        if (!BEAST_EXPECT(child))
            return;

        // The server's delta of the start ledger's child, with the signing fields of each
        // transaction removed: what a peer sends to force the fallback.
        auto const childHash = child->header().hash;
        auto const request = std::make_shared<protocol::TMReplayDeltaRequest>();
        request->set_ledgerhash(childHash.data(), childHash.size());
        auto const reply = std::make_shared<protocol::TMReplayDeltaResponse>(
            net.server.msgHandler.processReplayDeltaRequest(request));
        BEAST_EXPECT(!reply->has_error());
        BEAST_EXPECT(reply->transaction_size() > 0);
        stripSigningFields(*reply);
        BEAST_EXPECT(
            net.client.clientMsgHandler.processReplayDeltaResponse(reply) ==
            ReplayMsgStatus::Malformed);

        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        // Every delta was replayed: none fell back to InboundLedgers.
        BEAST_EXPECT(net.client.noDeltaFellBack(finalHash, totalReplay));
        auto const last = net.client.ledgerMaster.getLedgerByHash(finalHash);
        if (BEAST_EXPECT(last))
            BEAST_EXPECT(last->header().hash == finalHash);
    }

    void
    testStrippedDeltaDelays(int totalReplay = 4)
    {
        testcase(
            "A stripped delta of a ledger whose parent lacks WitnessSeparation only delays it");
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::StripFirstDeltaReply,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        for (int i = 0; i < totalReplay - 1; ++i)
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        net.client.ledgerMaster.storeLedger(l);

        // Each delta's first reply has no signing fields. The start ledger's child refuses it;
        // each later delta gets it while its parent is not local, waits for the parent, and then
        // asks peers again.
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        BEAST_EXPECT(net.client.noDeltaFellBack(finalHash, totalReplay));
        auto const last = net.client.ledgerMaster.getLedgerByHash(finalHash);
        if (BEAST_EXPECT(last))
            BEAST_EXPECT(last->header().hash == finalHash);
    }

    void
    testStop()
    {
        testcase("stop before timeout");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses;
        BEAST_EXPECT(net.client.checkStatus(
            finalHash, totalReplay, TaskStatus::NotDone, TaskStatus::NotDone, deltaStatuses));

        BEAST_EXPECT(net.client.countsAsExpected(1, 1, 0));
        net.client.replayer.stop();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testSkipListBadReply()
    {
        testcase("SkipListAcquire bad reply");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1 + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::DropAll,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        auto const skipList = net.client.findSkipListAcquire(finalHash);

        std::uint8_t payload[55] = {0x6A, 0x09, 0xE6, 0x67, 0xF3, 0xBC, 0xC9, 0x08, 0xB2};
        auto const item = makeShamapitem(UInt256(12345), Slice(payload, sizeof(payload)));
        skipList->processData(l->seq(), item);

        std::vector<TaskStatus> const deltaStatuses;
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Failed, deltaStatuses));

        // add another task
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay + 1);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Failed, deltaStatuses));
        BEAST_EXPECT(net.client.countsAsExpected(2, 1, 0));
    }

    void
    testLedgerDeltaBadReply()
    {
        testcase("LedgerDeltaAcquire bad reply");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropLedgerDeltaReply,
            InboundLedgersBehavior::DropAll,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.ledgerMaster.storeLedger(l);
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        auto const delta = net.client.findLedgerDeltaAcquire(l->header().parentHash);
        delta->processData(
            l->header(),  // wrong ledger info
            std::map<std::uint32_t, std::shared_ptr<STTx const>>(),
            false);
        BEAST_EXPECT(net.client.taskStatus(delta) == TaskStatus::Failed);
        BEAST_EXPECT(
            net.client.taskStatus(net.client.findTask(finalHash, totalReplay)) ==
            TaskStatus::Failed);

        // add another task
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay + 1);
        BEAST_EXPECT(
            net.client.taskStatus(net.client.findTask(finalHash, totalReplay + 1)) ==
            TaskStatus::Failed);
    }

    void
    testLedgerReplayOverlap()
    {
        testcase("Overlap tasks");
        int const totalReplay = 5;
        NetworkOfTwo net(
            *this,
            {.initLedgers = (totalReplay * 3) + 1},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);
        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        std::vector<TaskStatus> deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        // same range, same reason
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        BEAST_EXPECT(net.client.countsAsExpected(1, 1, totalReplay - 1));
        // same range, different reason
        net.client.replayer.replay(InboundLedger::Reason::CONSENSUS, finalHash, totalReplay);
        BEAST_EXPECT(net.client.countsAsExpected(2, 1, totalReplay - 1));

        // no overlap
        for (int i = 0; i < totalReplay + 2; ++i)
        {
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        }
        auto const finalHashEarly = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHashEarly, totalReplay);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHashEarly,
            totalReplay,
            TaskStatus::Completed,
            TaskStatus::Completed,
            deltaStatuses));  // deltaStatuses no change
        BEAST_EXPECT(net.client.waitForLedgers(finalHashEarly, totalReplay));
        BEAST_EXPECT(net.client.countsAsExpected(3, 2, 2 * (totalReplay - 1)));

        // partial overlap
        l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        auto const finalHashMoreEarly = l->header().parentHash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHashMoreEarly, totalReplay);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHashMoreEarly,
            totalReplay,
            TaskStatus::Completed,
            TaskStatus::Completed,
            deltaStatuses));  // deltaStatuses no change
        BEAST_EXPECT(net.client.waitForLedgers(finalHashMoreEarly, totalReplay));
        BEAST_EXPECT(net.client.countsAsExpected(4, 3, (2 * (totalReplay - 1)) + 2));

        // cover
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay * 3);
        deltaStatuses = std::vector<TaskStatus>((totalReplay * 3) - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash,
            totalReplay * 3,
            TaskStatus::Completed,
            TaskStatus::Completed,
            deltaStatuses));  // deltaStatuses changed
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay * 3));
        BEAST_EXPECT(net.client.countsAsExpected(5, 3, (totalReplay * 3) - 1));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    run() override
    {
        testProofPath();
        testReplayDelta();
        testTruncatedHeader();
        testTaskParameter();
        testConfig();
        testHandshake();
        testAllLocal(1);
        testAllLocal(3);
        testAllInboundLedgers(1);
        testAllInboundLedgers(4);
        testPeerSetBehavior(PeerSetBehavior::Good, 1);
        testPeerSetBehavior(PeerSetBehavior::Good);
        testPeerSetBehavior(PeerSetBehavior::DropAlternate);
        testPeerSetBehavior(PeerSetBehavior::Repeat);
        testWitnessSeparation();
        testStrippedDeltaRefused();
        testStrippedDeltaDelays();
        testStop();
        testSkipListBadReply();
        testLedgerDeltaBadReply();
        testLedgerReplayOverlap();
    }
};

struct LedgerReplayerTimeout_test : public beast::unit_test::Suite
{
    void
    testSkipListTimeout()
    {
        testcase("SkipListAcquire timeout");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> const deltaStatuses;
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Failed, deltaStatuses));

        // sweep
        BEAST_EXPECT(net.client.countsAsExpected(1, 1, 0));
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testLedgerDeltaTimeout()
    {
        testcase("LedgerDeltaAcquire timeout");
        int const totalReplay = 3;
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1},
            PeerSetBehavior::DropAll,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        auto const l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        net.client.ledgerMaster.storeLedger(l);
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);

        std::vector<TaskStatus> deltaStatuses(totalReplay - 1, TaskStatus::Failed);
        deltaStatuses.back() = TaskStatus::Completed;  // in client ledgerMaster
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Failed, TaskStatus::Completed, deltaStatuses));

        // sweep
        BEAST_EXPECT(net.client.countsAsExpected(1, 1, totalReplay - 1));
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }

    void
    testWitnessSeparationLate(int totalReplay = 8)
    {
        testcase("WitnessSeparation ledgers while InboundLedgers delivers late");
        NetworkOfTwo net(
            *this,
            {.initLedgers = totalReplay + 1, .features = jtx::testableAmendments()},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Late,
            PeerFeature::LedgerReplayEnabled);

        auto l = net.server.ledgerMaster.getClosedLedger();
        UInt256 const finalHash = l->header().hash;
        for (int i = 0; i < totalReplay - 1; ++i)
            l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
        net.client.ledgerMaster.storeLedger(l);

        // Every delta gets its peer's stripped reply at once, before its parent is local. The
        // parent of the second delta arrives after kLateDelay, when a delta that counts its
        // timeouts has failed.
        net.client.replayer.replay(InboundLedger::Reason::GENERIC, finalHash, totalReplay);
        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        BEAST_EXPECT(net.client.waitAndCheckStatus(
            finalHash, totalReplay, TaskStatus::Completed, TaskStatus::Completed, deltaStatuses));
        BEAST_EXPECT(net.client.waitForLedgers(finalHash, totalReplay));

        BEAST_EXPECT(net.client.allDeltasFellBack(finalHash, totalReplay));
        auto const last = net.client.ledgerMaster.getLedgerByHash(finalHash);
        if (BEAST_EXPECT(last))
            BEAST_EXPECT(last->header().hash == finalHash);
    }

    void
    run() override
    {
        testSkipListTimeout();
        testLedgerDeltaTimeout();
        testWitnessSeparationLate();
    }
};

struct LedgerReplayerLong_test : public beast::unit_test::Suite
{
    void
    run() override
    {
        testcase("Acquire 1000 ledgers");
        int const totalReplay = 250;
        int const rounds = 4;
        NetworkOfTwo net(
            *this,
            {.initLedgers = (totalReplay * rounds) + 1},
            PeerSetBehavior::Good,
            InboundLedgersBehavior::Good,
            PeerFeature::LedgerReplayEnabled);

        std::vector<UInt256> finishHashes;
        auto l = net.server.ledgerMaster.getClosedLedger();
        for (int i = 0; i < rounds; ++i)
        {
            finishHashes.push_back(l->header().hash);
            for (int j = 0; j < totalReplay; ++j)
            {
                l = net.server.ledgerMaster.getLedgerByHash(l->header().parentHash);
            }
        }
        BEAST_EXPECT(finishHashes.size() == rounds);

        for (int i = 0; i < rounds; ++i)
        {
            net.client.replayer.replay(
                InboundLedger::Reason::GENERIC, finishHashes[i], totalReplay);
        }

        std::vector<TaskStatus> const deltaStatuses(totalReplay - 1, TaskStatus::Completed);
        for (int i = 0; i < rounds; ++i)
        {
            BEAST_EXPECT(net.client.waitAndCheckStatus(
                finishHashes[i],
                totalReplay,
                TaskStatus::Completed,
                TaskStatus::Completed,
                deltaStatuses));
        }

        BEAST_EXPECT(net.client.waitForLedgers(finishHashes[0], totalReplay * rounds));
        BEAST_EXPECT(net.client.countsAsExpected(rounds, rounds, rounds * (totalReplay - 1)));

        // sweep
        net.client.replayer.sweep();
        BEAST_EXPECT(net.client.countsAsExpected(0, 0, 0));
    }
};

BEAST_DEFINE_TESTSUITE(LedgerReplay, app, xrpl);
BEAST_DEFINE_TESTSUITE_PRIO(LedgerReplayer, app, xrpl, 1);
BEAST_DEFINE_TESTSUITE(LedgerReplayerTimeout, app, xrpl);
BEAST_DEFINE_TESTSUITE_MANUAL(LedgerReplayerLong, app, xrpl);

}  // namespace xrpl::test
