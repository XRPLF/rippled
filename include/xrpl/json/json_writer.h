#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>

#include <concepts>
#include <cstddef>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace json {

class Value;

namespace detail {

/**
 * Reports whether a writer with @p policy writes the secret mask in place
 * of @p value.
 *
 * @param value The value to write.
 * @param policy The policy of the writer.
 * @return True if the writer replaces @p value with the mask. A value whose
 *         origin is not an enumerator of SecretOrigin is masked under every
 *         policy.
 */
[[nodiscard]] inline bool
isMasked(Value const& value, SecretPolicy policy) noexcept
{
    switch (value.secretOrigin())
    {
        case SecretOrigin::None:
            return false;
        case SecretOrigin::Reply:
            return policy == SecretPolicy::Mask;
        case SecretOrigin::Request:
            return policy != SecretPolicy::RevealAll;
    }
    return true;
}

}  // namespace detail

/**
 * @brief Abstract class for writers.
 */
class WriterBase
{
public:
    virtual ~WriterBase() = default;
    virtual std::string
    write(Value const& root) = 0;
};

/**
 * @brief Outputs a Value in [JSON](https://www.json.org) format without formatting (not human
 * friendly).
 *
 * The JSON document is written in a single line. It is not intended for 'human' consumption, but
 * may be useful to support features such as RPC where bandwidth is limited.
 *
 * @see Reader, Value
 */

class FastWriter : public WriterBase
{
public:
    /**
     * @param policy Selects which secrets the writer reveals.
     */
    explicit FastWriter(SecretPolicy policy = SecretPolicy::Mask) : policy_(policy)
    {
    }

    ~FastWriter() override = default;

public:  // overridden from Writer
    std::string
    write(Value const& root) override;

private:
    /**
     * Appends the compact text of a value to the document. A secret that
     * the policy of the writer masks is written as the secret mask.
     *
     * @param value The value to write.
     */
    void
    writeValue(Value const& value);

    std::string document_;
    SecretPolicy policy_;
};

/**
 * @brief Writes a Value in [JSON](https://www.json.org) format in a human friendly way.
 *
 * The rules for line break and indent are as follows:
 * - Object value:
 *     - if empty then print {} without indent and line break
 *     - if not empty then print '{', line break & indent, print one value per line and then
 *       unindent and line break and print '}'.
 * - Array value:
 *     - if empty then print [] without indent and line break
 *     - if the array contains no object value, empty array or some other value types, and all
 *       the values fit on one line, then print the array on a single line.
 *     - otherwise, if the values do not fit on one line, or the array contains object or non
 *       empty array, then print one value per line.
 *
 * @see Reader, Value
 */
class StyledWriter : public WriterBase
{
public:
    /**
     * @param policy Selects which secrets the writer reveals.
     */
    explicit StyledWriter(SecretPolicy policy = SecretPolicy::Mask);
    ~StyledWriter() override = default;

public:  // overridden from Writer
    /**
     * @brief Serialize a Value in [JSON](https://www.json.org) format.
     *
     * @param root Value to serialize.
     * @return String containing the JSON document that represents the root value.
     */
    std::string
    write(Value const& root) override;

private:
    /**
     * Appends the indented text of a value to the document. A secret that
     * the policy of the writer masks is written as the secret mask.
     *
     * While isMultilineArray collects the elements of an array, the text
     * goes to the list of elements and not to the document.
     *
     * @param value The value to write.
     */
    void
    writeValue(Value const& value);

    void
    writeArrayValue(Value const& value);

    /**
     * Selects the layout of an array. Unless the array has too many
     * elements for one line, or has an element that is an array or an
     * object with content, the function also collects the text of each
     * element for writeArrayValue. An element that the policy of the writer
     * masks counts as one string.
     *
     * @param value The array.
     * @return True if the array is written with one element on each line.
     */
    bool
    isMultilineArray(Value const& value);

    void
    pushValue(std::string const& value);
    void
    writeIndent();
    void
    writeWithIndent(std::string const& value);
    void
    indent();
    void
    unindent();

    using ChildValues = std::vector<std::string>;

    ChildValues childValues_;
    std::string document_;
    std::string indentString_;
    int rightMargin_{74};
    int indentSize_{3};
    bool addChildValues_{};
    SecretPolicy policy_;
};

/**
 * @brief Writes a Value in [JSON](https://www.json.org) format in a human friendly way, to a
 * stream rather than to a string.
 *
 * The rules for line break and indent are as follows:
 * - Object value:
 *     - if empty then print {} without indent and line break
 *     - if not empty then print '{', line break & indent, print one value per line and then
 *       unindent and line break and print '}'.
 * - Array value:
 *     - if empty then print [] without indent and line break
 *     - if the array contains no object value, empty array or some other value types, and all
 *       the values fit on one line, then print the array on a single line.
 *     - otherwise, if the values do not fit on one line, or the array contains object or non
 *       empty array, then print one value per line.
 *
 * Every secret is masked.
 *
 * @param indentation Each level will be indented by this amount extra.
 * @see Reader, Value
 */
class StyledStreamWriter
{
public:
    StyledStreamWriter(std::string indentation = "\t");
    ~StyledStreamWriter() = default;

public:
    /**
     * @brief Serialize a Value in [JSON](https://www.json.org) format.
     *
     * @param out Stream to write to. (Can be ostringstream, e.g.)
     * @param root Value to serialize.
     * @note There is no point in deriving from Writer, since write() should not return a value.
     */
    void
    write(std::ostream& out, Value const& root);

private:
    /**
     * Writes the indented text of a value to the stream. Each secret is
     * written as the secret mask.
     *
     * While isMultilineArray collects the elements of an array, the text
     * goes to the list of elements and not to the stream.
     *
     * @param value The value to write.
     */
    void
    writeValue(Value const& value);

    void
    writeArrayValue(Value const& value);

    /**
     * Selects the layout of an array. Unless the array has too many
     * elements for one line, or has an element that is an array or an
     * object with content, the function also collects the text of each
     * element for writeArrayValue. An element that is a secret counts as
     * one string.
     *
     * @param value The array.
     * @return True if the array is written with one element on each line.
     */
    bool
    isMultilineArray(Value const& value);

    void
    pushValue(std::string const& value);
    void
    writeIndent();
    void
    writeWithIndent(std::string const& value);
    void
    indent();
    void
    unindent();

    using ChildValues = std::vector<std::string>;

    ChildValues childValues_;
    std::ostream* document_{nullptr};
    std::string indentString_;
    int rightMargin_{74};
    std::string indentation_;
    bool addChildValues_{};
};

std::string
valueToString(Int value);
std::string
valueToString(UInt value);
std::string
valueToString(double value);
std::string
valueToString(bool value);
std::string
valueToQuotedString(char const* value);

/**
 * @brief Output using the StyledStreamWriter. Every secret is masked.
 * @see json::operator>>()
 */
std::ostream&
operator<<(std::ostream&, Value const& root);

//------------------------------------------------------------------------------

// Helpers for stream
namespace detail {

template <class Write>
void
writeString(Write const& write, std::string const& s)
{
    write(s.data(), s.size());
}

/**
 * Reports whether a writer accepts no more output.
 *
 * @param write The writer.
 * @return The result of write.full() for a writer that has that member,
 *         else false.
 */
template <class Write>
[[nodiscard]] constexpr bool
isFull(Write const& write)
{
    if constexpr (requires {
                      { write.full() } -> std::convertible_to<bool>;
                  })
    {
        return write.full();
    }
    else
    {
        return false;
    }
}

/**
 * Writes @p value as compact JSON. The walk of the value ends when the
 * writer is full (see isFull).
 *
 * @param write Invocable with signature void(void const*, std::size_t) that
 *              receives the output.
 * @param value The value to write.
 * @param policy Selects which secrets are revealed.
 */
template <class Write>
void
writeValue(Write const& write, Value const& value, SecretPolicy policy)
{
    if (isFull(write))
        return;

    if (isMasked(value, policy))
    {
        write(kQuotedSecretMask.data(), kQuotedSecretMask.size());
        return;
    }

    switch (value.type())
    {
        case ValueType::Null:
            write("null", 4);
            break;

        case ValueType::Int:
            writeString(write, valueToString(value.asInt()));
            break;

        case ValueType::UInt:
            writeString(write, valueToString(value.asUInt()));
            break;

        case ValueType::Real:
            writeString(write, valueToString(value.asDouble()));
            break;

        case ValueType::String:
            writeString(write, valueToQuotedString(value.asSecretCString()));
            break;

        case ValueType::Boolean:
            writeString(write, valueToString(value.asBool()));
            break;

        case ValueType::Array: {
            write("[", 1);
            int const size = value.size();
            for (int index = 0; index < size; ++index)
            {
                if (isFull(write))
                    break;
                if (index > 0)
                    write(",", 1);
                writeValue(write, value[index], policy);
            }
            write("]", 1);
            break;
        }

        case ValueType::Object: {
            Value::Members const members = value.getMemberNames();
            write("{", 1);
            for (auto it = members.begin(); it != members.end(); ++it)
            {
                if (isFull(write))
                    break;
                std::string const& name = *it;
                if (it != members.begin())
                    write(",", 1);

                writeString(write, valueToQuotedString(name.c_str()));
                write(":", 1);
                writeValue(write, value[name], policy);
            }
            write("}", 1);
            break;
        }
    }
}

}  // namespace detail

/**
 * Stream compact JSON to the specified function. Every secret is masked.
 *
 * @param jv The json::Value to write
 * @param write Invocable with signature void(void const*, std::size_t) that
 *              is called when output should be written to the stream.
 */
template <class Write>
void
stream(json::Value const& jv, Write const& write)
{
    detail::writeValue(write, jv, SecretPolicy::Mask);
    write("\n", 1);
}

/**
 * Decorator for streaming out compact json
 *
 * Use
 *
 *     json::Value jv;
 *     out << json::Compact{jv}
 *
 * to write a single-line, compact version of `jv` to the stream, rather
 * than the styled format that comes from undecorated streaming. Every secret
 * is masked.
 */
class Compact
{
    json::Value jv_;

public:
    /**
     * Wrap a json::Value for compact streaming
     *
     * @param jv The json::Value to stream
     *
     * @note For now, we do not support wrapping lvalues to avoid
     *       potentially costly copies. If we find a need, we can consider
     *       adding support for compact lvalue streaming in the future.
     */
    Compact(json::Value&& jv) : jv_{std::move(jv)}
    {
    }

    /**
     * @return The wrapped value.
     */
    [[nodiscard]] json::Value const&
    value() const noexcept
    {
        return jv_;
    }

    friend std::ostream&
    operator<<(std::ostream& o, Compact const& cJv)
    {
        detail::writeValue(
            [&o](void const* data, std::size_t n) { o.write(static_cast<char const*>(data), n); },
            cJv.jv_,
            SecretPolicy::Mask);
        return o;
    }
};

/**
 * Writes the wrapped value into a log message as the overloads for a
 * json::Value in json_value.h do: one compact line, masked and cut.
 *
 * @param stream The journal stream or the scoped stream of the message.
 * @param value The wrapper of the value to write.
 * @return The scoped stream that carries the message.
 */
/** @{ */
beast::Journal::ScopedStream
operator<<(beast::Journal::Stream const& stream, Compact const& value);
beast::Journal::ScopedStream const&
operator<<(beast::Journal::ScopedStream const& stream, Compact const& value);
/** @} */

}  // namespace json
