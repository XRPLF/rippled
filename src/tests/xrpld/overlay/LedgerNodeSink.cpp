#include <xrpld/overlay/detail/LedgerNodeSink.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/shamap/SHAMapNodeID.h>

#include <gtest/gtest.h>

#include <xrpl.pb.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace xrpl {

namespace {

// The wire sizes of the nodes of one walk, in walk order.
constexpr auto kSizes = std::to_array<std::size_t>({100, 200, 300, 400});

// The node caps of the cases where only the byte cap matters.
constexpr auto kManyNodes = 1'000uz;

/**
 * @brief The bytes of the first nodes of the walk.
 *
 * @param count How many nodes to sum.
 * @return The sum of the first `count` sizes of kSizes.
 */
constexpr std::size_t
prefixSum(std::size_t count)
{
    auto sum = 0uz;
    for (auto i = 0uz; i < count; ++i)
        sum += kSizes[i];
    return sum;
}

/**
 * @brief The caps of a reply and how many nodes of one walk it takes.
 */
struct SinkCase
{
    std::string_view name;
    LedgerNodeSink::Limits limits;
    // How many nodes of the walk the reply holds after it.
    std::size_t expectedNodes;
    // Whether the reply takes another requested node after the walk.
    bool takesAnother;
};

constexpr auto kSinkCases = std::to_array<SinkCase>({
    // The node that reaches the byte cap exactly is kept, and the walk stops after it.
    {
        .name = "bytes_equal_to_a_prefix_sum",
        .limits = {.softNodes = kManyNodes, .hardNodes = kManyNodes, .bytes = prefixSum(2)},
        .expectedNodes = 2,
        .takesAnother = false,
    },
    // The node that crosses the byte cap is kept too.
    {
        .name = "bytes_one_below_a_prefix_sum",
        .limits = {.softNodes = kManyNodes, .hardNodes = kManyNodes, .bytes = prefixSum(2) - 1},
        .expectedNodes = 2,
        .takesAnother = false,
    },
    // A node larger than the whole byte cap still goes out, so the requester makes progress.
    {
        .name = "bytes_below_the_first_node",
        .limits = {.softNodes = kManyNodes, .hardNodes = kManyNodes, .bytes = 1},
        .expectedNodes = 1,
        .takesAnother = false,
    },
    {
        .name = "room_for_the_whole_walk",
        .limits = {.softNodes = kManyNodes, .hardNodes = kManyNodes, .bytes = prefixSum(4) + 1},
        .expectedNodes = kSizes.size(),
        .takesAnother = true,
    },
    // The hard node cap stops the walk before the byte cap does.
    {
        .name = "node_cap_wins",
        .limits = {.softNodes = 3, .hardNodes = 3, .bytes = prefixSum(4)},
        .expectedNodes = 3,
        .takesAnother = false,
    },
    // The byte cap stops the walk before the hard node cap does.
    {
        .name = "byte_cap_wins",
        .limits = {.softNodes = 3, .hardNodes = 3, .bytes = prefixSum(1)},
        .expectedNodes = 1,
        .takesAnother = false,
    },
    // A walk that the reply took goes on past the soft cap up to the hard cap, but the reply takes
    // no other requested node.
    {
        .name = "walk_goes_past_the_soft_cap",
        .limits = {.softNodes = 1, .hardNodes = 3, .bytes = prefixSum(4)},
        .expectedNodes = 3,
        .takesAnother = false,
    },
});

/**
 * @brief A fixture with one case of the table as its parameter.
 */
struct LedgerNodeSinkTest : ::testing::TestWithParam<SinkCase>
{
};

}  // namespace

// Feeds one walk to the sink the way SHAMap::getNodeFat() does: node by node, until add() returns
// false. The reply holds a prefix of the walk, and the node that reaches a cap is in it.
TEST_P(LedgerNodeSinkTest, one_walk_stops_at_the_first_cap)
{
    auto const& testCase = GetParam();

    protocol::TMLedgerData reply;
    LedgerNodeSink sink{reply, testCase.limits, false};
    ASSERT_TRUE(sink.takesRequest());

    std::array<Blob, kSizes.size()> wires;
    for (auto i = 0uz; i < kSizes.size(); ++i)
    {
        wires[i] = Blob(kSizes[i], static_cast<std::uint8_t>(i));
        if (!sink.add(SHAMapNodeID{}, true, makeSlice(wires[i])))
            break;
    }

    ASSERT_EQ(static_cast<std::size_t>(reply.nodes_size()), testCase.expectedNodes);
    EXPECT_EQ(sink.spent(), prefixSum(testCase.expectedNodes));
    EXPECT_EQ(sink.takesRequest(), testCase.takesAnother);
    for (auto i = 0uz; i < testCase.expectedNodes; ++i)
    {
        auto const& data = reply.nodes(static_cast<int>(i)).nodedata();
        EXPECT_EQ(data, std::string(wires[i].begin(), wires[i].end()));
    }
}

INSTANTIATE_TEST_SUITE_P(
    LedgerNodeSink,
    LedgerNodeSinkTest,
    ::testing::ValuesIn(kSinkCases),
    [](::testing::TestParamInfo<SinkCase> const& info) { return std::string{info.param.name}; });

TEST(LedgerNodeSink, a_zero_byte_cap_takes_no_request)
{
    protocol::TMLedgerData reply;
    LedgerNodeSink const sink{
        reply, {.softNodes = kManyNodes, .hardNodes = kManyNodes, .bytes = 0}, false};
    EXPECT_FALSE(sink.takesRequest());
}

TEST(LedgerNodeSink, a_zero_node_cap_takes_no_request)
{
    protocol::TMLedgerData reply;
    LedgerNodeSink const sink{
        reply, {.softNodes = 0, .hardNodes = kManyNodes, .bytes = prefixSum(4)}, false};
    EXPECT_FALSE(sink.takesRequest());
}

// Without LedgerNodeDepth each node gives its ID. With it, an inner node gives its ID and a leaf
// gives its depth.
TEST(LedgerNodeSink, each_node_gives_its_position_as_the_requester_supports)
{
    static constexpr auto kLimits =
        LedgerNodeSink::Limits{.softNodes = kManyNodes, .hardNodes = kManyNodes, .bytes = 1'000};
    static constexpr auto kBranch = 5u;
    auto const id = SHAMapNodeID{}.getChildNodeID(kBranch);
    auto const wire = Blob(kSizes[0], 0);

    protocol::TMLedgerData plain;
    LedgerNodeSink plainSink{plain, kLimits, false};
    EXPECT_TRUE(plainSink.add(id, true, makeSlice(wire)));
    EXPECT_TRUE(plainSink.add(id, false, makeSlice(wire)));
    for (auto const& node : plain.nodes())
    {
        EXPECT_EQ(node.nodeid(), id.getRawString());
        EXPECT_FALSE(node.has_id());
        EXPECT_FALSE(node.has_depth());
    }

    protocol::TMLedgerData withDepth;
    LedgerNodeSink depthSink{withDepth, kLimits, true};
    EXPECT_TRUE(depthSink.add(id, true, makeSlice(wire)));
    EXPECT_TRUE(depthSink.add(id, false, makeSlice(wire)));
    ASSERT_EQ(withDepth.nodes_size(), 2);

    auto const& leaf = withDepth.nodes(0);
    EXPECT_FALSE(leaf.has_nodeid());
    EXPECT_FALSE(leaf.has_id());
    EXPECT_EQ(leaf.depth(), id.getDepth());

    auto const& inner = withDepth.nodes(1);
    EXPECT_FALSE(inner.has_nodeid());
    EXPECT_FALSE(inner.has_depth());
    EXPECT_EQ(inner.id(), id.getRawString());
}

}  // namespace xrpl
