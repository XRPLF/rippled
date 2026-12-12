#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/scope.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/nodestore/Backend.h>
#include <xrpl/nodestore/Factory.h>
#include <xrpl/nodestore/Manager.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/nodestore/Scheduler.h>
#include <xrpl/nodestore/Types.h>
#include <xrpl/shamap/Family.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::test {

namespace {

/**
 * @brief A node store backend whose reads can fail.
 *
 * It keeps its records in a memory backend. While the failure flag is set, a
 * read throws, as a NuDB backend does on a read error.
 */
class FailingFetchBackend : public node_store::Backend
{
    /**
     * @brief The backend that holds the records.
     */
    std::unique_ptr<node_store::Backend> backend_;

    /**
     * @brief Each read throws while this flag is set.
     */
    std::atomic<bool> const& failFetch_;

public:
    /**
     * @brief Wrap a backend.
     *
     * @param backend The backend that holds the records.
     * @param failFetch The flag that makes each read throw while it is set. It must outlive this
     *     object.
     */
    FailingFetchBackend(
        std::unique_ptr<node_store::Backend> backend,
        std::atomic<bool> const& failFetch)
        : backend_(std::move(backend)), failFetch_(failFetch)
    {
    }

    /**
     * @brief Read a record from the wrapped backend.
     *
     * @param hash The key of the record.
     * @param pObject Receives the record.
     * @return The status of the read.
     * @throws std::runtime_error While the failure flag is set.
     */
    node_store::Status
    fetch(UInt256 const& hash, std::shared_ptr<NodeObject>* pObject) override
    {
        if (failFetch_)
            Throw<std::runtime_error>("Read error in the node store backend");
        return backend_->fetch(hash, pObject);
    }

    /**
     * @brief Get the name of the wrapped backend.
     *
     * @return The name.
     */
    std::string
    getName() override
    {
        return backend_->getName();
    }

    /**
     * @brief Open the wrapped backend.
     *
     * @param createIfMissing Create the database files if necessary.
     */
    void
    open(bool createIfMissing) override
    {
        backend_->open(createIfMissing);
    }

    /**
     * @brief Check if the wrapped backend is open.
     *
     * @return `true` if the wrapped backend is open.
     */
    bool
    isOpen() override
    {
        return backend_->isOpen();
    }

    /**
     * @brief Close the wrapped backend.
     */
    void
    close() override
    {
        backend_->close();
    }

    /**
     * @brief Store a record in the wrapped backend.
     *
     * @param object The record.
     */
    void
    store(std::shared_ptr<NodeObject> const& object) override
    {
        backend_->store(object);
    }

    /**
     * @brief Store a group of records in the wrapped backend.
     *
     * @param batch The records.
     */
    void
    storeBatch(node_store::Batch const& batch) override
    {
        backend_->storeBatch(batch);
    }

    /**
     * @brief Synchronize the wrapped backend.
     */
    void
    sync() override
    {
        backend_->sync();
    }

    /**
     * @brief Visit each record of the wrapped backend.
     *
     * @param visitor The function to call with each record.
     */
    void
    forEach(std::function<void(std::shared_ptr<NodeObject>)> visitor) override
    {
        backend_->forEach(std::move(visitor));
    }

    /**
     * @brief Get the write load of the wrapped backend.
     *
     * @return The estimated number of pending write operations.
     */
    int
    getWriteLoad() override
    {
        return backend_->getWriteLoad();
    }

    /**
     * @brief Make the wrapped backend remove its contents when it is destroyed.
     */
    void
    setDeletePath() override
    {
        backend_->setDeletePath();
    }

    /**
     * @brief Get the number of file descriptors that the wrapped backend needs.
     *
     * @return The number of file descriptors.
     */
    [[nodiscard]] int
    fdRequired() const override
    {
        return backend_->fdRequired();
    }
};

/**
 * @brief The factory of FailingFetchBackend.
 *
 * It is registered with the node store manager for as long as it lives, so a
 * configuration can select it by name.
 */
class FailingFetchFactory : public node_store::Factory
{
public:
    /**
     * @brief The backend type name for the configuration.
     */
    static constexpr auto kName = "failing_fetch";

    /**
     * @brief Each read of a backend of this factory throws while this is set.
     */
    std::atomic<bool> failFetch{false};

    /**
     * @brief Remove the factory from the node store manager.
     */
    ~FailingFetchFactory() override
    {
        node_store::Manager::instance().erase(*this);
    }

    /**
     * @brief Register the factory with the node store manager.
     */
    FailingFetchFactory()
    {
        node_store::Manager::instance().insert(*this);
    }

    FailingFetchFactory(FailingFetchFactory const&) = delete;
    FailingFetchFactory&
    operator=(FailingFetchFactory const&) = delete;

    /**
     * @brief Get the backend type name.
     *
     * @return The name that selects this factory in the configuration.
     */
    [[nodiscard]] std::string
    getName() const override
    {
        return kName;
    }

    /**
     * @brief Create a memory backend wrapped in a FailingFetchBackend.
     *
     * @param keyBytes The size of a key.
     * @param parameters The configuration of the node store.
     * @param burstSize The burst size for the backend.
     * @param scheduler The scheduler for the backend.
     * @param journal The journal for the backend.
     * @return The backend.
     * @throws std::runtime_error If the memory backend factory is not registered.
     */
    std::unique_ptr<node_store::Backend>
    createInstance(
        std::size_t keyBytes,
        Section const& parameters,
        std::size_t burstSize,
        node_store::Scheduler& scheduler,
        beast::Journal journal) override
    {
        auto* const memory = node_store::Manager::instance().find("memory");
        if (memory == nullptr)
            Throw<std::runtime_error>("The memory backend factory is not registered");
        return std::make_unique<FailingFetchBackend>(
            memory->createInstance(keyBytes, parameters, burstSize, scheduler, journal), failFetch);
    }
};

/**
 * @brief The number of ledgers that each test case closes.
 *
 * It gives three sequences below the closed ledger.
 */
constexpr std::size_t kLedgersToClose = 4;

}  // namespace

struct NodeFamily_test : public beast::unit_test::Suite
{
    void
    testMissingNodeAcquireBySeqRepeats()
    {
        testcase("missingNodeAcquireBySeq dispatches every report");
        using namespace jtx;

        // The reported ledgers are in the local node store, so each acquisition completes at once
        // and InboundLedgers::find() shows which ones started.
        Env env{*this};
        for (std::size_t i = 0; i < kLedgersToClose; ++i)
            env.close();

        auto& family = env.app().getNodeFamily();
        auto& ledgers = env.app().getInboundLedgers();
        auto& master = env.app().getLedgerMaster();

        std::uint32_t const first = env.closed()->header().seq - 2;
        std::uint32_t const lower = first - 1;
        std::uint32_t const higher = first + 1;
        auto const firstHash = master.getHashBySeq(first);
        auto const lowerHash = master.getHashBySeq(lower);
        auto const higherHash = master.getHashBySeq(higher);
        if (!BEAST_EXPECT(firstHash.isNonZero() && lowerHash.isNonZero() && higherHash.isNonZero()))
            return;

        // The node hash only names the report in the log, so any value serves.
        UInt256 const nodeHash{1};

        // The first report starts an acquisition, which completes from the local store.
        BEAST_EXPECT(!ledgers.find(firstHash));
        family.missingNodeAcquireBySeq(first, nodeHash);
        auto const acquired = ledgers.find(firstHash);
        if (!BEAST_EXPECT(acquired))
            return;
        BEAST_EXPECT(acquired->isComplete());

        // A report for a lower sequence starts an acquisition once the first pass has finished.
        BEAST_EXPECT(!ledgers.find(lowerHash));
        family.missingNodeAcquireBySeq(lower, nodeHash);
        BEAST_EXPECT(ledgers.find(lowerHash));

        // A report for a higher sequence starts its own acquisition once the first pass has
        // finished.
        BEAST_EXPECT(!ledgers.find(higherHash));
        family.missingNodeAcquireBySeq(higher, nodeHash);
        BEAST_EXPECT(ledgers.find(higherHash));
    }

    void
    testMissingNodeAcquireBySeqThrowReleasesLatch()
    {
        testcase("missingNodeAcquireBySeq releases the latch on an exception");
        using namespace jtx;

        // Declared before the Env, so the backend never outlives the flag it reads.
        FailingFetchFactory factory;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->overwrite(
                        Sections::kNodeDatabase, Keys::kType, FailingFetchFactory::kName);
                    return cfg;
                })};
        for (std::size_t i = 0; i < kLedgersToClose; ++i)
            env.close();

        auto& family = env.app().getNodeFamily();
        auto& ledgers = env.app().getInboundLedgers();
        auto& master = env.app().getLedgerMaster();

        // A child of the closed ledger that was never closed itself, so its header is in neither
        // the node store nor its cache and the acquisition must read the backend. Registering it
        // as validated makes getHashBySeq() name it.
        auto const closed = master.getClosedLedger();
        auto const fake = std::make_shared<Ledger>(*closed, closed->header().closeTime);
        if (!BEAST_EXPECT(fake->setImmutable()))
            return;
        fake->setValidated();
        master.storeLedger(fake);

        std::uint32_t const fakeSeq = fake->header().seq;
        if (!BEAST_EXPECT(master.getHashBySeq(fakeSeq) == fake->header().hash))
            return;

        // The node hash only names the report in the log, so any value serves.
        UInt256 const nodeHash{1};

        // The read error throws out of the acquisition, with the latch mutex released.
        {
            factory.failFetch = true;
            ScopeExit const clearFailFetch{[&factory] { factory.failFetch = false; }};
            except<std::runtime_error>(
                [&] { family.missingNodeAcquireBySeq(fakeSeq, nodeHash); },
                "The read error did not reach the caller");
        }

        // The latch is released, so a report for a lower sequence starts a pass of its own.
        std::uint32_t const lower = fakeSeq - 2;
        auto const lowerHash = master.getHashBySeq(lower);
        if (!BEAST_EXPECT(lowerHash.isNonZero()))
            return;
        BEAST_EXPECT(!ledgers.find(lowerHash));
        family.missingNodeAcquireBySeq(lower, nodeHash);
        BEAST_EXPECT(ledgers.find(lowerHash));
    }

    void
    run() override
    {
        testMissingNodeAcquireBySeqRepeats();
        testMissingNodeAcquireBySeqThrowReleasesLatch();
    }
};

BEAST_DEFINE_TESTSUITE(NodeFamily, app, xrpl);

}  // namespace xrpl::test
