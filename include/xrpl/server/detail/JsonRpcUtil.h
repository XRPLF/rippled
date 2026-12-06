#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/json_value.h>

#include <cstddef>
#include <string_view>

namespace xrpl {

/**
 * Writes an HTTP reply with status @p status and body @p body to @p output.
 * Nothing is logged.
 *
 * The status line has the phrase of the Beast registry for @p status, and
 * the phrase of this server for 401 and 503.
 *
 * @param status The HTTP status code.
 * @param body The body.
 * @param output Where the reply bytes are written.
 */
void
writeHttpReply(int status, std::string_view body, json::Output const& output);

/**
 * Logs the line `HTTP Reply <status> <text>` at trace.
 *
 * The text is not masked, so it must be a fixed text of the server.
 *
 * @param j The journal the line is logged to.
 * @param status The HTTP status code.
 * @param text The text that follows the status.
 */
void
logHttpReply(beast::Journal j, int status, std::string_view text);

/**
 * Writes an HTTP reply with the body @p text and logs it with logHttpReply().
 *
 * The text is not masked, so use it only for a fixed text of the server.
 *
 * @param status The HTTP status code.
 * @param text The body.
 * @param output Where the reply bytes are written.
 * @param j The journal the status and the text are logged to.
 */
void
httpTextReply(int status, std::string_view text, json::Output const& output, beast::Journal j);

/**
 * Writes an HTTP reply whose body is the JSON value @p reply and a line end,
 * and logs the line `HTTP Reply <status> <reply>` at trace.
 *
 * The body is the reply as it is, so the client receives a key that the
 * server generated for it. The caller masks each part of a request that it
 * copies into the reply, with rpc::maskSecrets. The log line has each
 * secret field masked and is cut as each JSON value in a log line is.
 *
 * @param status The HTTP status code.
 * @param reply The value that is the body.
 * @param output Where the reply bytes are written.
 * @param j The journal the status and the body are logged to.
 * @return The size in bytes of the serialized value, without the line end.
 */
std::size_t
httpJsonReply(int status, json::Value const& reply, json::Output const& output, beast::Journal j);

}  // namespace xrpl
