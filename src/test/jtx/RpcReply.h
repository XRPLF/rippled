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
