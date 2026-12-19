#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/BasicConfig.h>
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
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::test {

/**
 * @brief A node store backend type whose reads throw on demand.
 *
 * The object registers itself with the node store manager for its lifetime. A database made with
 * the type "ThrowingMemory" keeps its nodes in a memory backend. A read throws while the object
 * is armed, or when the key of the read is marked as bad, as a disk backend does on an I/O error.
 * Instead, a read can return a status, as a backend does that reports an error as a status.
 *
 * @note Declare the object before the database or Env that uses it, so that it outlives them.
 */
class ThrowingBackendFactory : public node_store::Factory
{
public:
    ThrowingBackendFactory()
    {
        node_store::Manager::instance().insert(*this);
    }

    ~ThrowingBackendFactory() override
    {
        node_store::Manager::instance().erase(*this);
    }

    ThrowingBackendFactory(ThrowingBackendFactory const&) = delete;
    ThrowingBackendFactory&
    operator=(ThrowingBackendFactory const&) = delete;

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
     * @brief Create a memory backend whose reads throw on demand.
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
            Throw<std::logic_error>("ThrowingBackendFactory: no memory backend");
        return std::make_unique<Backend>(
            *this, memory->createInstance(keyBytes, parameters, burstSize, scheduler, journal));
    }

    /**
     * @brief Set whether every read throws.
     *
     * @param armed True to make every read throw, false to make the reads work.
     */
    void
    arm(bool armed)
    {
        failure_ = armed ? Failure::StdException : Failure::None;
    }

    /**
     * @brief Make every read return a status, without an exception and without a node, as a
     * backend does that reports an error as a status.
     *
     * Call arm(false) to make the reads work again.
     *
     * @param status The status that every read returns.
     */
    void
    armStatus(node_store::Status status)
    {
        status_ = status;
        failure_ = Failure::Status;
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
     * @brief Make every read of one key throw, as a record that does not decode does.
     *
     * @param key The key of the bad record.
     */
    void
    markBad(UInt256 const& key)
    {
        std::scoped_lock const lock(mutex_);
        bad_.insert(key);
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
     * @brief A type that a read throws and that does not derive from std::exception.
     */
    struct NotAnException
    {
    };

    enum class Failure { None, StdException, Other, Status };

    /**
     * @brief Get the way the read of one key fails.
     *
     * @param key The key of the read.
     * @return The failure that the read must show.
     */
    [[nodiscard]] Failure
    failureFor(UInt256 const& key) const
    {
        if (auto const failure = failure_.load(); failure != Failure::None)
            return failure;
        std::scoped_lock const lock(mutex_);
        return bad_.contains(key) ? Failure::StdException : Failure::None;
    }

    /**
     * @brief A backend that forwards to another backend, except that a read can throw.
     */
    class Backend final : public node_store::Backend
    {
    public:
        /**
         * @brief Construct the backend.
         *
         * @param factory The factory that holds the throw state.
         * @param inner The backend that holds the nodes.
         */
        Backend(ThrowingBackendFactory& factory, std::unique_ptr<node_store::Backend> inner)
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
            auto const failure = factory_.failureFor(hash);
            if (failure != Failure::None)
            {
                if (failure == Failure::Status)
                    return factory_.status_.load();
                ++factory_.thrown_;
                if (failure == Failure::Other)
                {
                    // The type is not a std::exception on purpose, to reach a catch-all handler.
                    // NOLINTNEXTLINE(bugprone-std-exception-baseclass, hicpp-exception-baseclass)
                    throw NotAnException{};
                }
                Throw<std::runtime_error>("ThrowingBackendFactory: the read failed");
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
        ThrowingBackendFactory& factory_;
        std::unique_ptr<node_store::Backend> inner_;
    };

    std::atomic<Failure> failure_{Failure::None};
    std::atomic<node_store::Status> status_{node_store::Status::Ok};
    std::atomic<std::size_t> thrown_{0};
    mutable std::mutex mutex_;
    std::set<UInt256> bad_;
};

}  // namespace xrpl::test
