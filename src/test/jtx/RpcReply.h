#pragma once

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/jss.h>

#include <format>
#include <source_location>
#include <string>

namespace xrpl::test {

/**
 * Returns a member of a reply for a check, with no assertion on the type.
 *
 * @param value A reply, or a part of one.
 * @param name The name of the member.
 * @return The member, or a null value when @p value is not an object or
 *         has no such member. A check on a null value fails with a line.
 */
[[nodiscard]] inline json::Value const&
memberOf(json::Value const& value, json::StaticString const& name)
{
    return value.isObject() ? value[name] : json::Value::kNull;
}

/**
 * Returns the `error` object of a reply.
 *
 * @param reply A whole reply.
 * @return The `error` object of the reply, or a null value when the reply
 *         has none.
 */
[[nodiscard]] inline json::Value const&
errorObject(json::Value const& reply)
{
    auto const& error = memberOf(reply, jss::error);
    return error.isObject() ? error : json::Value::kNull;
}

/**
 * Reports whether a reply has the JSON-RPC 2.0 envelope.
 *
 * @param reply A whole reply.
 * @return True for an `error` object with `code` and `message` and with no
 *         `error_code` and no `status`, and for a reply with `jsonrpc` and
 *         `result` and with no `status` at the two levels.
 */
[[nodiscard]] inline bool
isSpecEnvelope(json::Value const& reply)
{
    if (!reply.isObject())
        return false;

    if (reply.isMember(jss::error))
    {
        auto const& error = reply[jss::error];
        return error.isObject() && error.isMember(jss::code) && error.isMember(jss::message) &&
            !error.isMember(jss::error_code) && !error.isMember(jss::status);
    }

    auto const& result = reply[jss::result];
    return reply.isMember(jss::jsonrpc) && reply.isMember(jss::result) &&
        !reply.isMember(jss::status) && !(result.isObject() && result.isMember(jss::status));
}

/**
 * Returns the payload of a reply in the form that the default envelope of
 * API versions 1 and 2 gives it, for a test that does not assert the envelope.
 *
 * @param reply A whole reply.
 * @return The `result` of a reply in the default envelope. For the JSON-RPC
 *         2.0 envelope, an object with the same members: `status`, and for
 *         an error `error_message` and the members of the error. A null
 *         value when @p reply is not an object, or when the `result` of a
 *         JSON-RPC 2.0 reply is not an object.
 */
[[nodiscard]] inline json::Value
rpcPayload(json::Value const& reply)
{
    if (!reply.isObject())
        return {};

    bool const spec = isSpecEnvelope(reply);

    if (spec && reply.isMember(jss::error))
    {
        auto const& error = reply[jss::error];
        auto const& data = memberOf(error, jss::data);
        json::Value payload = data.isObject() ? data : json::Value{json::ValueType::Object};
        if (data.isString())
        {
            payload[jss::error_message] = data;
        }
        else if (!payload.isMember(jss::error_message))
        {
            payload[jss::error_message] = error[jss::message];
        }
        payload[jss::status] = jss::error;
        return payload;
    }

    if (spec)
    {
        // Only an object can take `status`.
        auto payload = reply[jss::result];
        if (!payload.isObject())
            return {};
        payload[jss::status] = jss::success;
        return payload;
    }

    return reply[jss::result];
}

/**
 * Returns a whole reply in the default envelope of API versions 1 and 2.
 *
 * @param reply A whole reply.
 * @return @p reply when it does not have the JSON-RPC 2.0 envelope. Else an
 *         object with the payload of rpcPayload() under `result` and its
 *         `status` at the top level. A payload that is not an object has no
 *         `status`.
 */
[[nodiscard]] inline json::Value
rpcLegacyReply(json::Value const& reply)
{
    if (!isSpecEnvelope(reply))
        return reply;

    json::Value legacy(json::ValueType::Object);
    legacy[jss::result] = rpcPayload(reply);
    if (!legacy[jss::result].isObject())
        return legacy;
    legacy[jss::status] = legacy[jss::result][jss::status];
    return legacy;
}

/**
 * Checks that a reply is an error with a token, a code and a message.
 *
 * @param test The suite that records each check.
 * @param jv The result object of the reply.
 * @param err The `error` token expected.
 * @param code The `error_code` expected.
 * @param msg The `error_message` expected. When it is empty, the reply must
 *        have no message.
 * @param location The caller, which a failed check reports.
 */
inline void
checkErrorValue(
    beast::unit_test::Suite& test,
    json::Value const& jv,
    std::string const& err,
    ErrorCodeI code,
    std::string const& msg,
    std::source_location const location = std::source_location::current())
{
    auto const expect = [&](bool condition, std::string const& reason) {
        return test.expect(
            condition, reason, location.file_name(), static_cast<int>(location.line()));
    };
    auto const text = jv.toStyledString();

    if (!expect(jv.isObject(), std::format("The reply is not an object, {}", text)))
        return;
    if (expect(jv.isMember(jss::status), std::format("The reply has no status, {}", text)))
        expect(jv[jss::status] == "error", std::format("The status is not error, {}", text));
    if (expect(jv.isMember(jss::error), std::format("The reply has no error, {}", text)))
        expect(jv[jss::error] == err, std::format("Expected error {}, {}", err, text));
    if (expect(jv.isMember(jss::error_code), std::format("The reply has no error_code, {}", text)))
    {
        expect(
            jv[jss::error_code] == code,
            std::format("Expected error code {}, {}", static_cast<int>(code), text));
    }
    if (msg.empty())
    {
        expect(
            jv[jss::error_message] == json::ValueType::Null || jv[jss::error_message] == "",
            std::format("Expected no error message, {}", text));
    }
    else if (
        expect(
            jv.isMember(jss::error_message),
            std::format("The reply has no error_message, {}", text)))
    {
        expect(
            jv[jss::error_message] == msg,
            std::format("Expected error message \"{}\", {}", msg, text));
    }
}

}  // namespace xrpl::test
