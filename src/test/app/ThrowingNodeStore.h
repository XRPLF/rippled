#pragma once

#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/nodestore/Backend.h>
#include <xrpl/nodestore/Factory.h>
#include <xrpl/nodestore/Manager.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/nodestore/Scheduler.h>
#include <xrpl/nodestore/Types.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::test {

/**
 * @brief A node store backend type whose reads throw on demand.
 *
 * The object registers itself with the node store manager for its lifetime. An Env configured
 * with config() keeps its nodes in a memory backend, and every read of that backend throws while
 * the object is armed, as a disk backend does on an I/O error.
 *
 * @note Declare the object before the Env that uses it, so that it outlives the Env.
 */
class ThrowingNodeStore final : public node_store::Factory
{
public:
    ThrowingNodeStore()
    {
        node_store::Manager::instance().insert(*this);
    }

    ~ThrowingNodeStore() override
    {
        node_store::Manager::instance().erase(*this);
    }

    ThrowingNodeStore(ThrowingNodeStore const&) = delete;
    ThrowingNodeStore&
    operator=(ThrowingNodeStore const&) = delete;

    /**
     * @brief Get the backend type that selects this factory in the node database section.
     *
     * @return The type name.
     */
    [[nodiscard]] std::string
    getName() const override
    {
        return "ThrowingMemory";
    }

    /**
     * @brief Create a memory backend whose reads throw while this object is armed.
     *
     * @param keyBytes The fixed number of bytes per key.
     * @param parameters The node database section.
     * @param burstSize The backend burst size in bytes.
     * @param scheduler The scheduler for backend tasks.
     * @param journal The destination for log output.
     * @return The backend.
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
            Throw<std::logic_error>("ThrowingNodeStore: no memory backend");
        return std::make_unique<Backend>(
            *this, memory->createInstance(keyBytes, parameters, burstSize, scheduler, journal));
    }

    /**
     * @brief Make an Env configuration keep its nodes in a backend of this type.
     *
     * The node database keeps a cache in front of the backend. A test that must read an object
     * it stored earlier from the backend needs the cache age at zero, so that a sweep of the node
     * database drops every cached object that nothing else holds. This function sets it, and
     * the backend stores a copy of each object for the same reason. A test that arms the object
     * before it stores anything does not depend on either.
     *
     * @param cfg The configuration to change.
     * @return The changed configuration.
     */
    [[nodiscard]] std::unique_ptr<Config>
    config(std::unique_ptr<Config> cfg) const
    {
        cfg->overwrite(Sections::kNodeDatabase, Keys::kType, getName());
        cfg->overwrite(Sections::kNodeDatabase, Keys::kCacheAge, "0");
        return cfg;
    }

    /**
     * @brief Make the configuration of an Env that keeps its nodes in a backend of this type.
     *
     * @return The default Env configuration, changed by config().
     */
    [[nodiscard]] std::unique_ptr<Config>
    makeConfig() const
    {
        return config(jtx::envconfig());
    }

    /**
     * @brief Set whether the reads throw.
     *
     * @param armed True to make every read throw, false to make the reads work.
     */
    void
    arm(bool armed)
    {
        failure_ = armed ? Failure::StdException : Failure::None;
    }

    /**
     * @brief Make every read throw a value that does not derive from std::exception.
     *
     * Call arm(false) to make the reads work again.
     */
    void
    armNotAnException()
    {
        failure_ = Failure::Other;
    }

    /**
     * @brief Get the number of reads that threw.
     *
     * @return The number of reads.
     */
    [[nodiscard]] std::size_t
    thrown() const
    {
        return thrown_;
    }

private:
    /**
     * @brief A backend that forwards to another backend, except that a read throws while the
     * factory is armed.
     */
    class Backend final : public node_store::Backend
    {
    public:
        /**
         * @brief Construct the backend.
         *
         * @param factory The factory that holds the armed state.
         * @param inner The backend that holds the nodes.
         */
        Backend(ThrowingNodeStore& factory, std::unique_ptr<node_store::Backend> inner)
            : factory_(factory), inner_(std::move(inner))
        {
        }

        std::string
        getName() override
        {
            return inner_->getName();
        }

        void
        open(bool createIfMissing) override
        {
            inner_->open(createIfMissing);
        }

        bool
        isOpen() override
        {
            return inner_->isOpen();
        }

        void
        close() override
        {
            inner_->close();
        }

        node_store::Status
        fetch(UInt256 const& hash, std::shared_ptr<NodeObject>* pObject) override
        {
            auto const failure = factory_.failure_.load();
            if (failure != Failure::None)
            {
                ++factory_.thrown_;
                if (failure == Failure::Other)
                {
                    // The type is not a std::exception on purpose, to reach a catch-all handler.
                    // NOLINTNEXTLINE(bugprone-std-exception-baseclass, hicpp-exception-baseclass)
                    throw NotAnException{};
                }
                Throw<std::runtime_error>("ThrowingNodeStore: the read failed");
            }
            return inner_->fetch(hash, pObject);
        }

        void
        store(std::shared_ptr<NodeObject> const& object) override
        {
            // The memory backend keeps the pointer it is given. A copy is stored, so that the
            // cache of the node database is the only owner of its object and a sweep can drop it.
            inner_->store(
                NodeObject::createObject(
                    object->getType(), Blob{object->getData()}, object->getHash()));
        }

        void
        storeBatch(node_store::Batch const& batch) override
        {
            for (auto const& object : batch)
                store(object);
        }

        void
        sync() override
        {
            inner_->sync();
        }

        void
        forEach(std::function<void(std::shared_ptr<NodeObject>)> f) override
        {
            inner_->forEach(std::move(f));
        }

        int
        getWriteLoad() override
        {
            return inner_->getWriteLoad();
        }

        void
        setDeletePath() override
        {
            inner_->setDeletePath();
        }

        [[nodiscard]] int
        fdRequired() const override
        {
            return inner_->fdRequired();
        }

    private:
        ThrowingNodeStore& factory_;
        std::unique_ptr<node_store::Backend> inner_;
    };

    /**
     * @brief A type that a read throws and that does not derive from std::exception.
     */
    struct NotAnException
    {
    };

    enum class Failure { None, StdException, Other };

    std::atomic<Failure> failure_{Failure::None};
    std::atomic<std::size_t> thrown_{0};
};

}  // namespace xrpl::test
