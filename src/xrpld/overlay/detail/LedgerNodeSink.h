#pragma once

#include <xrpld/overlay/detail/Budget.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/shamap/SHAMapNodeID.h>

#include <xrpl.pb.h>

#include <cstddef>

namespace xrpl {

/**
 * @brief Fills the nodes of a TMLedgerData reply up to a node cap and a byte
 * cap.
 *
 * Its add() is the visitor of SHAMap::getNodeFat(), so the walk stops where
 * the reply stops taking nodes. The node that reaches a cap is kept, so each
 * request that the reply takes adds at least one node, however large.
 */
class LedgerNodeSink
{
public:
    /**
     * @brief The caps of the reply.
     */
    struct Limits
    {
        // The reply takes no new requested node once it holds this many nodes.
        std::size_t softNodes;
        // The reply never holds more nodes than this.
        std::size_t hardNodes;
        // The reply takes no node once the node data reaches this many bytes.
        std::size_t bytes;
    };

    /**
     * @brief Start to fill a reply.
     *
     * @param reply The reply to fill. It holds no node yet.
     * @param limits The caps of the reply. `softNodes` is at most `hardNodes`.
     * @param useLedgerNodeDepth Whether the requester supports the
     *        LedgerNodeDepth protocol feature, which selects how each node
     *        gives its position.
     */
    LedgerNodeSink(protocol::TMLedgerData& reply, Limits const& limits, bool useLedgerNodeDepth)
        : reply_(reply)
        , limits_(limits)
        , budget_(limits.bytes)
        , useLedgerNodeDepth_(useLedgerNodeDepth)
    {
        XRPL_ASSERT(
            reply_.nodes_size() == 0 && limits_.softNodes <= limits_.hardNodes,
            "xrpl::LedgerNodeSink::LedgerNodeSink : empty reply and ordered caps");
    }

    /**
     * @brief Tell whether to walk one more requested node.
     *
     * @return Whether the reply takes the nodes of one more requested node.
     *         When true, the next add() is in the caps.
     */
    [[nodiscard]] bool
    takesRequest() const
    {
        return nodes() < limits_.softNodes && !budget_.isExhausted();
    }

    /**
     * @brief Append one node to the reply and charge its bytes.
     *
     * When the requester supports LedgerNodeDepth, an inner node gives its ID
     * and a leaf gives its depth. Otherwise each node gives its ID.
     *
     * @param nodeID The position of the node in its map.
     * @param isLeaf Whether the node is a leaf.
     * @param wire The node in wire form.
     * @return Whether the reply has room for another node.
     */
    bool
    add(SHAMapNodeID const& nodeID, bool isLeaf, Slice wire)
    {
        XRPL_ASSERT(hasRoom(), "xrpl::LedgerNodeSink::add : reply has room");

        auto* const node = reply_.add_nodes();
        node->set_nodedata(wire.data(), wire.size());
        budget_.spend(wire.size());

        if (!useLedgerNodeDepth_)
        {
            node->set_nodeid(nodeID.getRawString());
        }
        else if (isLeaf)
        {
            REACHABLE("xrpl::LedgerNodeSink::add : emit leaf depth in reply");
            node->set_depth(nodeID.getDepth());
        }
        else
        {
            REACHABLE("xrpl::LedgerNodeSink::add : emit inner id in reply");
            node->set_id(nodeID.getRawString());
        }

        return hasRoom();
    }

    /**
     * @brief Tell how much node data the reply holds.
     *
     * @return The bytes of node data in the reply.
     */
    [[nodiscard]] std::size_t
    spent() const
    {
        return budget_.spent();
    }

private:
    /**
     * @brief Tell whether the current walk may go on.
     *
     * @return Whether the reply takes another node of a request it took.
     */
    [[nodiscard]] bool
    hasRoom() const
    {
        return nodes() < limits_.hardNodes && !budget_.isExhausted();
    }

    /**
     * @brief Tell how many nodes the reply holds.
     *
     * @return How many nodes the reply holds.
     */
    [[nodiscard]] std::size_t
    nodes() const
    {
        return static_cast<std::size_t>(reply_.nodes_size());
    }

    protocol::TMLedgerData& reply_;
    Limits limits_;
    Budget budget_;
    bool useLedgerNodeDepth_;
};

}  // namespace xrpl
