#include <xrpl/protocol/ErrorCodes.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <type_traits>

namespace xrpl {

// A row cannot be written without a status.
static_assert(!std::is_constructible_v<rpc::ErrorInfo, ErrorCodeI, char const*, char const*>);

namespace {

/**
 * The numbers between `RpcBadSyntax` and `RpcLast` that have no row in the
 * error table: those no enumerator uses, and `RpcReportingUnsupported` (91),
 * the one enumerator the table does not list.
 */
constexpr auto kGaps = std::to_array<int>({
    5,  8,  20, 24, 25, 26, 27, 28, 34, 38, 39, 54, 55, 56,
    59, 60, 61, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91,
});

}  // namespace

TEST(ErrorCodes, exactly_the_listed_codes_have_no_row)
{
    // The gap set is written by hand, so an enumerator added without a row fails here.
    for (int code = RpcBadSyntax; code <= RpcLast; ++code)
    {
        auto const& info = rpc::getErrorInfo(static_cast<ErrorCodeI>(code));
        bool const isGap = info.code == RpcUnknown;
        EXPECT_EQ(isGap, std::ranges::contains(kGaps, code)) << "code " << code;

        // A code with no row reports the placeholder.
        if (isGap)
        {
            EXPECT_STREQ(info.token.cStr(), "unknown") << "code " << code;
        }
    }
}

TEST(ErrorCodes, every_code_names_an_http_status)
{
    // Literal values, so that a wrong row fails.
    EXPECT_EQ(rpc::errorCodeHttpStatus(RpcActMalformed), 400);
    EXPECT_EQ(rpc::errorCodeHttpStatus(RpcActNotFound), 404);
    EXPECT_EQ(rpc::errorCodeHttpStatus(RpcAlreadyMultisig), 400);
    EXPECT_EQ(rpc::errorCodeHttpStatus(RpcAlreadySingleSig), 400);

    // Every row names a status of its own. A code with no row reports the placeholder's, which the
    // default constructor fixes at 200.
    for (int code = RpcBadSyntax; code <= RpcLast; ++code)
    {
        auto const status = rpc::errorCodeHttpStatus(static_cast<ErrorCodeI>(code));
        if (std::ranges::contains(kGaps, code))
        {
            EXPECT_EQ(status, 200) << "code " << code;
        }
        else
        {
            EXPECT_NE(status, 200) << "code " << code;
        }
    }
}

}  // namespace xrpl
