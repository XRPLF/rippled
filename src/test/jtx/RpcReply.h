#pragma once

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/jss.h>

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

}  // namespace xrpl::test
