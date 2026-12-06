#include <test/jtx/RpcReply.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/jss.h>

#include <string>
#include <string_view>
#include <vector>

namespace xrpl::test {

/**
 * Tests the readers of RpcReply.h on replies that are written by hand.
 */
class RpcReply_test : public beast::unit_test::Suite
{
    // The codes of the JSON-RPC 2.0 specification that the replies below have.
    static constexpr json::Int kInvalidRequest = -32600;
    static constexpr json::Int kServerError = -32000;

    /**
     * A JSON-RPC 2.0 error with its reason as a string under `data`.
     *
     * @return The reply.
     */
    static json::Value
    specError()
    {
        json::Value reply(json::ValueType::Object);
        reply[jss::jsonrpc] = std::string{rpc::kJsonRpcVersion};
        reply[jss::id] = 1;
        reply[jss::error] = json::ValueType::Object;
        reply[jss::error][jss::code] = kInvalidRequest;
        reply[jss::error][jss::message] = "Invalid Request";
        reply[jss::error][jss::data] = "Request is not a JSON object";
        return reply;
    }

    /**
     * A JSON-RPC 2.0 error of a handler: the text of the handler as `message`,
     * and the token and the code of the error under `data`.
     *
     * @return The reply.
     */
    static json::Value
    specHandlerError()
    {
        json::Value reply(json::ValueType::Object);
        reply[jss::jsonrpc] = std::string{rpc::kJsonRpcVersion};
        reply[jss::id] = 1;
        reply[jss::error] = json::ValueType::Object;
        reply[jss::error][jss::code] = kServerError;
        reply[jss::error][jss::message] = "Invalid parameters.";
        reply[jss::error][jss::data] = json::ValueType::Object;
        reply[jss::error][jss::data][jss::error] = "invalidParams";
        reply[jss::error][jss::data][jss::error_code] = RpcInvalidParams;
        return reply;
    }

    /**
     * A JSON-RPC 2.0 success: a `result` with no `status` at the two levels.
     *
     * @return The reply.
     */
    static json::Value
    specSuccess()
    {
        json::Value reply(json::ValueType::Object);
        reply[jss::jsonrpc] = std::string{rpc::kJsonRpcVersion};
        reply[jss::id] = 2;
        reply[jss::result] = json::ValueType::Object;
        reply[jss::result][jss::ledger_index] = 3;
        return reply;
    }

    /**
     * A success in the default envelope of API versions 1 and 2.
     *
     * @return The reply.
     */
    static json::Value
    legacySuccess()
    {
        json::Value reply(json::ValueType::Object);
        reply[jss::result] = json::ValueType::Object;
        reply[jss::result][jss::status] = jss::success;
        reply[jss::result][jss::ledger_index] = 3;
        return reply;
    }

    void
    testOnlyTheSpecificationEnvelopeIsRecognized()
    {
        testcase("Only the JSON-RPC 2.0 envelope is recognized as it");

        json::Value statusAtTheTop(json::ValueType::Object);
        statusAtTheTop[jss::status] = jss::success;
        statusAtTheTop[jss::result] = json::ValueType::Object;

        // A WebSocket reply of API versions 1 and 2 has the `jsonrpc` of its request.
        json::Value webSocket(json::ValueType::Object);
        webSocket[jss::jsonrpc] = std::string{rpc::kJsonRpcVersion};
        webSocket[jss::status] = jss::success;
        webSocket[jss::type] = jss::response;
        webSocket[jss::result] = json::ValueType::Object;

        json::Value withErrorCode = specError();
        withErrorCode[jss::error][jss::error_code] = RpcInvalidParams;

        struct Case
        {
            std::string_view label;
            json::Value reply;
            bool spec;
        };
        std::vector<Case> const cases{
            {.label = "error with a string under data", .reply = specError(), .spec = true},
            {.label = "error of a handler", .reply = specHandlerError(), .spec = true},
            {.label = "success", .reply = specSuccess(), .spec = true},
            {.label = "status under result", .reply = legacySuccess(), .spec = false},
            {.label = "status at the top level", .reply = statusAtTheTop, .spec = false},
            {.label = "WebSocket reply with jsonrpc", .reply = webSocket, .spec = false},
            {.label = "error object with error_code", .reply = withErrorCode, .spec = false},
            {.label = "not an object", .reply = "text", .spec = false},
        };
        for (auto const& c : cases)
            BEAST_EXPECTS(isSpecEnvelope(c.reply) == c.spec, std::string{c.label});
    }

    void
    testPayloadIsOneShapeAcrossEnvelopes()
    {
        testcase("A payload has one form for each envelope");

        // A handler failure has the token and the code in `data`, and its `message` becomes
        // `error_message`.
        {
            auto const payload = rpcPayload(specHandlerError());
            BEAST_EXPECTS(payload[jss::error] == "invalidParams", to_string(payload));
            BEAST_EXPECTS(payload[jss::error_code] == RpcInvalidParams, to_string(payload));
            BEAST_EXPECTS(payload[jss::error_message] == "Invalid parameters.", to_string(payload));
            BEAST_EXPECTS(payload[jss::status] == jss::error, to_string(payload));
        }

        // An `error_message` in `data` wins over `message`.
        {
            auto reply = specHandlerError();
            reply[jss::error][jss::code] = rpc::kJsonRpcMethodNotFound;
            reply[jss::error][jss::message] = rpc::kJsonRpcMethodNotFoundMessage;
            reply[jss::error][jss::data][jss::error] = "unknownCmd";
            reply[jss::error][jss::data][jss::error_code] = RpcUnknownCommand;
            reply[jss::error][jss::data][jss::error_message] = "Unknown method.";

            auto const payload = rpcPayload(reply);
            BEAST_EXPECTS(payload[jss::error] == "unknownCmd", to_string(payload));
            BEAST_EXPECTS(payload[jss::error_message] == "Unknown method.", to_string(payload));
        }

        // A string in `data` is the `error_message`.
        {
            auto const payload = rpcPayload(specError());
            BEAST_EXPECTS(!payload.isMember(jss::error), to_string(payload));
            BEAST_EXPECTS(
                payload[jss::error_message] == "Request is not a JSON object", to_string(payload));
            BEAST_EXPECTS(payload[jss::status] == jss::error, to_string(payload));
        }

        // With no `data`, the `message` is the `error_message`.
        {
            auto reply = specError();
            reply[jss::error][jss::code] = rpc::kJsonRpcForbidden;
            reply[jss::error][jss::message] = "Forbidden";
            reply[jss::error].removeMember(jss::data);

            auto const payload = rpcPayload(reply);
            BEAST_EXPECTS(!payload.isMember(jss::error), to_string(payload));
            BEAST_EXPECTS(payload[jss::error_message] == "Forbidden", to_string(payload));
            BEAST_EXPECTS(payload[jss::status] == jss::error, to_string(payload));
        }

        // A JSON-RPC 2.0 success gets `status`.
        {
            auto const payload = rpcPayload(specSuccess());
            BEAST_EXPECTS(payload[jss::ledger_index] == 3, to_string(payload));
            BEAST_EXPECTS(payload[jss::status] == jss::success, to_string(payload));
        }

        // The payload of the default envelope is its `result`.
        {
            auto const reply = legacySuccess();
            BEAST_EXPECT(rpcPayload(reply) == reply[jss::result]);
        }

        // A reply that is not an object has no payload.
        BEAST_EXPECT(rpcPayload("text").isNull());

        // A JSON-RPC 2.0 reply with a `result` that is not an object has no payload.
        {
            auto reply = specSuccess();
            reply[jss::result] = json::Value{json::ValueType::Array};
            reply[jss::result].append(1);
            BEAST_EXPECTS(rpcPayload(reply).isNull(), to_string(reply));
        }
    }

    void
    testLegacyReplyKeepsTheOuterShape()
    {
        testcase("A whole reply gets the default envelope");

        auto const legacy = rpcLegacyReply(specSuccess());
        BEAST_EXPECTS(legacy[jss::status] == jss::success, to_string(legacy));
        BEAST_EXPECTS(legacy[jss::result][jss::ledger_index] == 3, to_string(legacy));

        auto const failed = rpcLegacyReply(specError());
        BEAST_EXPECTS(failed[jss::status] == jss::error, to_string(failed));
        BEAST_EXPECTS(
            failed[jss::result][jss::error_message] == "Request is not a JSON object",
            to_string(failed));

        // A JSON-RPC 2.0 reply with a `result` that is not an object gets no `status`.
        {
            auto reply = specSuccess();
            reply[jss::result] = 1;
            auto const bare = rpcLegacyReply(reply);
            BEAST_EXPECTS(bare[jss::result].isNull(), to_string(bare));
            BEAST_EXPECTS(!bare.isMember(jss::status), to_string(bare));
        }

        // A reply in the default envelope is returned as it is.
        json::Value reply = legacySuccess();
        reply[jss::status] = jss::success;
        BEAST_EXPECT(rpcLegacyReply(reply) == reply);
    }

public:
    void
    run() override
    {
        testOnlyTheSpecificationEnvelopeIsRecognized();
        testPayloadIsOneShapeAcrossEnvelopes();
        testLegacyReplyKeepsTheOuterShape();
    }
};

BEAST_DEFINE_TESTSUITE(RpcReply, jtx, xrpl);

}  // namespace xrpl::test
