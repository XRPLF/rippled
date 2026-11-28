#pragma once

#include <xrpld/rpc/detail/RPCHelpers.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/core/LexicalCast.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::ledger_entry_helpers {

/**
 * Reports @p field as absent, with the token and the number of @p code.
 *
 * @param field The field the request did not name.
 * @param code The code whose token names the field.
 * @return The error, as an unexpected value.
 */
inline std::unexpected<json::Value>
missingFieldError(json::StaticString const field, ErrorCodeI code = RpcMalformedRequest)
{
    json::Value json = json::ValueType::Object;
    json[jss::error] = rpc::getErrorInfo(code).token;
    json[jss::error_code] = code;
    json[jss::error_message] = rpc::missingFieldMessage(std::string(field.cStr()));
    return std::unexpected(std::move(json));
}

/**
 * Reports @p field as holding something that is not @p type, with the token
 * and the number of @p code.
 *
 * @param code The code whose token names the field.
 * @param field The field whose value is wrong.
 * @param type The type the field was expected to hold, named in the message.
 * @return The error, as an unexpected value.
 */
inline std::unexpected<json::Value>
invalidFieldError(ErrorCodeI code, json::StaticString const field, std::string const& type)
{
    json::Value json = json::ValueType::Object;
    json[jss::error] = rpc::getErrorInfo(code).token;
    json[jss::error_code] = code;
    json[jss::error_message] = rpc::expectedFieldMessage(field, type);
    return std::unexpected(std::move(json));
}

/**
 * Reports @p message with the token and the number of @p code.
 *
 * Use it for a value of the right type that is wrong in a way that only the
 * caller can state.
 *
 * @param code The code whose token names the error.
 * @param message What is wrong.
 * @return The error, as an unexpected value.
 */
inline std::unexpected<json::Value>
malformedError(ErrorCodeI code, std::string const& message)
{
    json::Value json = json::ValueType::Object;
    json[jss::error] = rpc::getErrorInfo(code).token;
    json[jss::error_code] = code;
    json[jss::error_message] = message;
    return std::unexpected(std::move(json));
}

/**
 * Reports the first of @p fields the request does not name, if any.
 *
 * @param params The request's parameters.
 * @param fields The fields the request must name.
 * @param code The code whose token names a missing field. Defaults to
 *        `RpcMalformedRequest`, as missingFieldError's does.
 * @return true if every field is named, otherwise the error.
 */
inline std::expected<bool, json::Value>
hasRequired(
    json::Value const& params,
    std::initializer_list<json::StaticString> fields,
    ErrorCodeI code = RpcMalformedRequest)
{
    for (auto const field : fields)
    {
        if (!params.isMember(field) || params[field].isNull())
        {
            return missingFieldError(field, code);
        }
    }
    return true;
}

template <class T>
std::optional<T>
parse(json::Value const& param);

/**
 * Reads @p fieldName out of @p params, parsed as T.
 *
 * An absent or null field is a missing field. A value that does not parse is
 * an invalid field of @p expectedType.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param code The code whose token names an invalid value. A missing field
 *        has the token `malformedRequest`.
 * @param expectedType The type named in an invalid-field message.
 * @return The parsed value, or the error to report.
 */
template <class T>
std::expected<T, json::Value>
required(
    json::Value const& params,
    json::StaticString const fieldName,
    ErrorCodeI code,
    std::string const& expectedType)
{
    if (!params.isMember(fieldName) || params[fieldName].isNull())
    {
        return missingFieldError(fieldName);
    }
    if (auto obj = parse<T>(params[fieldName]))
    {
        return *obj;
    }
    return invalidFieldError(code, fieldName, expectedType);
}

template <>
inline std::optional<AccountID>
parse(json::Value const& param)
{
    if (!param.isString())
        return std::nullopt;

    auto const account = parseBase58<AccountID>(param.asString());
    if (!account || account->isZero())
    {
        return std::nullopt;
    }

    return account;
}

/**
 * Reads @p fieldName out of @p params as an AccountID, as
 * required<AccountID> does.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param code The code whose token names an invalid value. See required().
 * @return The parsed value, or the error to report.
 */
inline std::expected<AccountID, json::Value>
requiredAccountID(json::Value const& params, json::StaticString const fieldName, ErrorCodeI code)
{
    return required<AccountID>(params, fieldName, code, "AccountID");
}

inline std::optional<Blob>
parseHexBlob(json::Value const& param, std::size_t maxLength)
{
    if (!param.isString())
        return std::nullopt;

    auto blob = strUnHex(param.asString());
    if (!blob || blob->empty() || blob->size() > maxLength)
        return std::nullopt;

    return blob;
}

/**
 * Reads @p fieldName out of @p params as a non-empty hex string of at most
 * @p maxLength bytes.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param maxLength The largest number of bytes the value may decode to.
 * @param code The code whose token names an invalid value. See required().
 * @return The parsed value, or the error to report.
 */
inline std::expected<Blob, json::Value>
requiredHexBlob(
    json::Value const& params,
    json::StaticString const fieldName,
    std::size_t maxLength,
    ErrorCodeI code)
{
    if (!params.isMember(fieldName) || params[fieldName].isNull())
    {
        return missingFieldError(fieldName);
    }
    if (auto blob = parseHexBlob(params[fieldName], maxLength))
    {
        return *blob;
    }
    return invalidFieldError(code, fieldName, "hex string");
}

template <>
inline std::optional<std::uint32_t>
parse(json::Value const& param)
{
    if (param.isUInt() || (param.isInt() && param.asInt() >= 0))
        return param.asUInt();

    if (param.isString())
    {
        std::uint32_t v = 0;
        if (beast::lexicalCastChecked(v, param.asString()))
            return v;
    }

    return std::nullopt;
}

/**
 * Reads @p fieldName out of @p params as a 32-bit unsigned number, as
 * required<std::uint32_t> does.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param code The code whose token names an invalid value. See required().
 * @return The parsed value, or the error to report.
 */
inline std::expected<std::uint32_t, json::Value>
requiredUInt32(json::Value const& params, json::StaticString const fieldName, ErrorCodeI code)
{
    return required<std::uint32_t>(params, fieldName, code, "number");
}

template <>
inline std::optional<UInt256>
parse(json::Value const& param)
{
    UInt256 uNodeIndex;
    if (!param.isString() || !uNodeIndex.parseHex(param.asString()))
    {
        return std::nullopt;
    }

    return uNodeIndex;
}

/**
 * Reads @p fieldName out of @p params as a 256-bit hash, as required<UInt256>
 * does.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param code The code whose token names an invalid value. See required().
 * @return The parsed value, or the error to report.
 */
inline std::expected<UInt256, json::Value>
requiredUInt256(json::Value const& params, json::StaticString const fieldName, ErrorCodeI code)
{
    return required<UInt256>(params, fieldName, code, "Hash256");
}

template <>
inline std::optional<UInt192>
parse(json::Value const& param)
{
    UInt192 field;
    if (!param.isString() || !field.parseHex(param.asString()))
    {
        return std::nullopt;
    }

    return field;
}

/**
 * Reads @p fieldName out of @p params as a 192-bit hash, as required<UInt192>
 * does.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param code The code whose token names an invalid value. See required().
 * @return The parsed value, or the error to report.
 */
inline std::expected<UInt192, json::Value>
requiredUInt192(json::Value const& params, json::StaticString const fieldName, ErrorCodeI code)
{
    return required<UInt192>(params, fieldName, code, "Hash192");
}

template <>
inline std::optional<Asset>
parse(json::Value const& param)
{
    try
    {
        return assetFromJson(param);
    }
    catch (std::runtime_error const&)
    {
        return std::nullopt;
    }
}

/**
 * Reads @p fieldName out of @p params as an Asset, as required<Asset> does.
 *
 * @param params The request parameters.
 * @param fieldName The field to read.
 * @param code The code whose token names an invalid value. See required().
 * @return The parsed value, or the error to report.
 */
inline std::expected<Asset, json::Value>
requiredAsset(json::Value const& params, json::StaticString const fieldName, ErrorCodeI code)
{
    return required<Asset>(params, fieldName, code, "Asset");
}

}  // namespace xrpl::ledger_entry_helpers
