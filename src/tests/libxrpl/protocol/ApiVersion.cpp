#include <xrpl/protocol/ApiVersion.h>

#include <xrpl/json/json_value.h>

#include <gtest/gtest.h>

using namespace xrpl;

TEST(ApiVersion, invariants)
{
    static_assert(rpc::kApiMinimumSupportedVersion <= rpc::kApiMaximumSupportedVersion);
    static_assert(rpc::kApiMinimumSupportedVersion <= rpc::kApiMaximumValidVersion);
    static_assert(rpc::kApiMaximumSupportedVersion <= rpc::kApiMaximumValidVersion);
    static_assert(rpc::kApiBetaVersion <= rpc::kApiMaximumValidVersion);
}

// Update when we change versions
TEST(ApiVersion, versions)
{
    static_assert(rpc::kApiMinimumSupportedVersion >= 1);
    static_assert(rpc::kApiMinimumSupportedVersion < 2);
    static_assert(rpc::kApiMaximumSupportedVersion >= 2);
    static_assert(rpc::kApiMaximumSupportedVersion < 3);
    static_assert(rpc::kApiMaximumValidVersion >= 3);
    static_assert(rpc::kApiMaximumValidVersion < 4);
    static_assert(rpc::kApiBetaVersion >= 3);
    static_assert(rpc::kApiBetaVersion < 4);
}

TEST(ApiVersion, names_spec_version)
{
    // An integer of the first such version or above, signed or unsigned.
    EXPECT_TRUE(rpc::namesSpecVersion(json::Value{rpc::kApiMinimumSpecVersion.value}));
    EXPECT_TRUE(rpc::namesSpecVersion(json::Value{3}));
    EXPECT_TRUE(rpc::namesSpecVersion(json::Value{99u}));
    EXPECT_TRUE(rpc::namesSpecVersion(json::Value{3000000000u}));

    // An integer below it.
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{rpc::kApiMinimumSpecVersion.value - 1}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{0}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{-3}));

    // A value that is not an integer, and an absent member.
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{"3"}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{3.0}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{true}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{json::ValueType::Object}));
    EXPECT_FALSE(rpc::namesSpecVersion(json::Value{json::ValueType::Array}));
}
