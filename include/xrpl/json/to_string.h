#pragma once

#include <xrpl/json/Secret.h>
#include <xrpl/json/json_writer.h>

#include <string>

namespace json {

/**
 * Writes a json::Value to an std::string, on one line.
 *
 * @param value The value to write.
 * @param policy Selects which secrets are revealed.
 * @return The JSON text.
 */
std::string
to_string(Value const& value, SecretPolicy policy = SecretPolicy::Mask);

/**
 * Writes a json::Value to an std::string, in the human friendly layout.
 *
 * @param value The value to write.
 * @param policy Selects which secrets are revealed.
 * @return The JSON text.
 */
std::string
pretty(Value const& value, SecretPolicy policy = SecretPolicy::Mask);

}  // namespace json
