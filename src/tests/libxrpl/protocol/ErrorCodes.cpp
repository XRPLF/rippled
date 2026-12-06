#include <xrpl/protocol/ErrorCodes.h>

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/jss.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <string>
#include <tuple>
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

/**
 * The code, the number, the token, the message and the HTTP status of each
 * handler error. The values are literals, so that a wrong row of the error
 * table fails.
 */
using HandlerError = std::tuple<ErrorCodeI, int, char const*, char const*, int>;
constexpr auto kHandlerErrors = std::to_array<HandlerError>({
    {RpcInvalidTransaction, 100, "invalidTransaction", "Transaction is invalid.", 400},
    {RpcInternalSubmit, 101, "internalSubmit", "Internal error during submit.", 500},
    {RpcInternalJson, 102, "internalJson", "Internal error during JSON handling.", 500},
    {RpcInternalSimulate, 103, "internalSimulate", "Internal error during simulate.", 500},
    {RpcFieldNotFoundTransaction, 104, "fieldNotFoundTransaction", "Missing required field.", 400},
    {RpcNotYetImplemented, 105, "notYetImplemented", "Not yet implemented.", 400},
    {RpcTransactionNotFound, 106, "transactionNotFound", "Transaction not found.", 404},
    {RpcMalformedRequest, 107, "malformedRequest", "Request is malformed.", 400},
    {RpcNotStandAlone, 108, "notStandAlone", "Server is not running stand-alone.", 501},
    {RpcMalformedAccount, 109, "malformedAccount", "Account is malformed.", 400},
    {RpcMalformedAddress, 110, "malformedAddress", "Address is malformed.", 400},
    {RpcMalformedAuthorized, 111, "malformedAuthorized", "Authorized is malformed.", 400},
    {
        RpcMalformedAuthorizedCredentials,
        112,
        "malformedAuthorizedCredentials",
        "AuthorizedCredentials is malformed.",
        400,
    },
    {RpcMalformedBroker, 113, "malformedBroker", "Broker is malformed.", 400},
    {RpcMalformedCurrency, 114, "malformedCurrency", "Currency is malformed.", 400},
    {RpcMalformedDirRoot, 115, "malformedDirRoot", "DirRoot is malformed.", 400},
    {RpcMalformedDocumentID, 116, "malformedDocumentID", "DocumentID is malformed.", 400},
    {RpcMalformedMPTIssuanceID, 117, "malformedMPTIssuanceID", "MPTIssuanceID is malformed.", 400},
    {
        RpcMalformedMPTokenIssuance,
        118,
        "malformedMPTokenIssuance",
        "MPTokenIssuance is malformed.",
        400,
    },
    {RpcMalformedOwner, 119, "malformedOwner", "Owner is malformed.", 400},
    {RpcMalformedSeq, 120, "malformedSeq", "Seq is malformed.", 400},
    {RpcMalformedSponsee, 121, "malformedSponsee", "Sponsee is malformed.", 400},
    {RpcMalformedSponsor, 122, "malformedSponsor", "Sponsor is malformed.", 400},
    {
        RpcApiVersionConflict,
        123,
        "apiVersionConflict",
        "Subscriptions on one connection must all name the same api_version.",
        400,
    },
});

/**
 * Names a handler error by the token of its row.
 *
 * @param info The row.
 * @return The token.
 */
[[nodiscard]] std::string
handlerErrorName(::testing::TestParamInfo<HandlerError> const& info)
{
    auto const& [code, number, token, message, status] = info.param;
    return token;
}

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
    EXPECT_EQ(rpc::errorCodeHttpStatus(RpcHighFee), 402);
    EXPECT_EQ(rpc::errorCodeHttpStatus(RpcDbDeserialization), 502);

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

namespace {

struct HandlerErrorTest : ::testing::TestWithParam<HandlerError>
{
};

}  // namespace

TEST_P(HandlerErrorTest, handler_error_has_a_fixed_code_token_message_and_status)
{
    auto const& [code, number, token, message, status] = GetParam();
    EXPECT_EQ(static_cast<int>(code), number);
    auto const& info = rpc::getErrorInfo(code);
    EXPECT_STREQ(info.token.cStr(), token);
    EXPECT_STREQ(info.message.cStr(), message);
    EXPECT_EQ(rpc::errorCodeHttpStatus(code), status);
}

TEST_P(HandlerErrorTest, handler_error_is_its_token_alone_below_api_version_3)
{
    auto const& [code, number, token, message, status] = GetParam();
    for (auto const apiVersion : {1u, 2u})
    {
        json::Value reply{json::ValueType::Object};
        rpc::injectVersionedError(code, apiVersion, reply);
        EXPECT_EQ(reply.size(), 1u) << "API version " << apiVersion;
        EXPECT_EQ(reply[jss::error].asString(), token) << "API version " << apiVersion;
    }

    json::Value reply{json::ValueType::Object};
    rpc::injectVersionedError(code, 3u, reply);
    EXPECT_EQ(reply.size(), 3u);
    EXPECT_EQ(reply[jss::error].asString(), token);
    EXPECT_EQ(reply[jss::error_code].asInt(), number);
    EXPECT_EQ(reply[jss::error_message].asString(), message);
}

INSTANTIATE_TEST_SUITE_P(
    ErrorCodes,
    HandlerErrorTest,
    ::testing::ValuesIn(kHandlerErrors),
    handlerErrorName);

}  // namespace xrpl
