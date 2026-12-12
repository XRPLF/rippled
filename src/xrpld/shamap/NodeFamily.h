#pragma once

#include <xrpld/app/main/CollectorManager.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/shamap/Family.h>
#include <xrpl/shamap/FullBelowCache.h>
#include <xrpl/shamap/TreeNodeCache.h>

#include <cstdint>
#include <memory>
#include <mutex>

namespace xrpl {

class Application;

class NodeFamily : public Family
{
public:
    NodeFamily() = delete;
    NodeFamily(NodeFamily const&) = delete;
    NodeFamily(NodeFamily&&) = delete;

    NodeFamily&
    operator=(NodeFamily const&) = delete;

    NodeFamily&
    operator=(NodeFamily&&) = delete;

    NodeFamily(Application& app, CollectorManager& cm);

    node_store::Database&
    db() override
    {
        return db_;
    }

    [[nodiscard]] node_store::Database const&
    db() const override
    {
        return db_;
    }

    beast::Journal const&
    journal() override
    {
        return j_;
    }

    std::shared_ptr<FullBelowCache>
    getFullBelowCache() override
    {
        return fbCache_;
    }

    std::shared_ptr<TreeNodeCache>
    getTreeNodeCache() override
    {
        return tnCache_;
    }

    void
    sweep() override;

    void
    reset() override;

    /**
     * @brief Start an acquisition of the ledger that a missing-node report names.
     *
     * One pass runs at a time. While a pass runs, a report for a newer ledger makes the pass
     * acquire that ledger next, and a report for an older ledger is dropped. When the pass has
     * acquired the highest sequence that it saw, the next report starts a new pass. This also
     * holds when the acquisition throws.
     *
     * @param seq The sequence of the ledger that the node belongs to.
     * @param nodeHash The hash of the missing node, for the log.
     */
    void
    missingNodeAcquireBySeq(std::uint32_t seq, UInt256 const& nodeHash) override;

    void
    missingNodeAcquireByHash(UInt256 const& hash, std::uint32_t seq) override
    {
        acquire(hash, seq);
    }

private:
    Application& app_;
    node_store::Database& db_;
    beast::Journal const j_;

    std::shared_ptr<FullBelowCache> fbCache_;
    std::shared_ptr<TreeNodeCache> tnCache_;

    // Missing node handler
    LedgerIndex maxSeq_{0};
    std::mutex maxSeqMutex_;

    void
    acquire(UInt256 const& hash, std::uint32_t seq);
};

}  // namespace xrpl
