#include <xrpl/shamap/SHAMapInnerNode.h>

#include <tests/libxrpl/shamap/InnerNode.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/IntrusivePointer.h>  // IWYU pragma: keep
#include <xrpl/basics/SHAMapHash.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/detail/IntrusivePointer.ipp>  // IWYU pragma: keep
#include <xrpl/protocol/digest.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <gtest/gtest.h>

#include <array>
#include <tuple>
#include <vector>

namespace xrpl::tests {

namespace {

/**
 * @brief Make the children of an inner node, each with a hash that no other branch has.
 *
 * @param branches The branches that get a child.
 * @return One child per branch, with a hash derived from the branch number.
 */
[[nodiscard]] std::vector<InnerChild>
makeChildren(std::vector<unsigned int> const& branches)
{
    std::vector<InnerChild> children;
    children.reserve(branches.size());
    for (auto const branch : branches)
        children.push_back({.branch = branch, .hash = SHAMapHash{sha512Half(branch)}});
    return children;
}

/**
 * @brief Compute the hash of an inner node from the protocol definition.
 *
 * The hashed message is the four prefix bytes 'M', 'I', 'N', 0 and then the hash of each of the 16
 * branches in branch order, where an empty branch has the zero hash. A node without children has
 * the zero hash.
 *
 * @param children The branch and hash of each child of the node.
 * @return The hash that the node must have.
 */
[[nodiscard]] SHAMapHash
expectedHash(std::vector<InnerChild> const& children)
{
    if (children.empty())
        return SHAMapHash{};

    std::array<UInt256, SHAMapInnerNode::kBranchFactor> hashes{};
    for (auto const& child : children)
        hashes.at(child.branch) = child.hash.asUInt256();

    Blob message{'M', 'I', 'N', 0};
    for (auto const& hash : hashes)
        message.append_range(hash);

    return SHAMapHash{sha512Half(makeSlice(message))};
}

/**
 * @brief The wire form that a test node is built in.
 */
enum class WireForm { Full, Compressed };

/**
 * @brief The branches of an inner node that have a child, and the wire form of the node.
 */
using InnerNodeCase = std::tuple<std::vector<unsigned int>, WireForm>;

}  // namespace

class SHAMapInnerNodeHashTest : public testing::TestWithParam<InnerNodeCase>
{
};

TEST_P(SHAMapInnerNodeHashTest, hash_matches_protocol_definition)
{
    auto const& [branches, form] = GetParam();
    auto const children = makeChildren(branches);
    auto const expected = expectedHash(children);

    auto const node =
        form == WireForm::Full ? makeFullInnerNode(children) : makeCompressedInnerNode(children);
    ASSERT_TRUE(node);
    EXPECT_EQ(node->getHash(), expected);

    // A second computation gives the same hash.
    node->updateHash();
    EXPECT_EQ(node->getHash(), expected);
}

// The cases cover a node without children, one child at each end and in the
// middle, sparse nodes, a node one child short of full, and a full node.
INSTANTIATE_TEST_SUITE_P(
    BranchLayouts,
    SHAMapInnerNodeHashTest,
    testing::Combine(
        testing::Values(
            std::vector<unsigned int>{},
            std::vector<unsigned int>{0},
            std::vector<unsigned int>{7},
            std::vector<unsigned int>{15},
            std::vector<unsigned int>{0, 15},
            std::vector<unsigned int>{1, 4, 9},
            std::vector<unsigned int>{0, 2, 3, 5, 6, 8, 10, 11, 12, 13, 14},
            std::vector<unsigned int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14},
            std::vector<unsigned int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}),
        testing::Values(WireForm::Full, WireForm::Compressed)));

}  // namespace xrpl::tests
