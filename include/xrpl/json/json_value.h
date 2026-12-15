#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/json/json_forwards.h>

#include <concepts>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

/**
 * @brief JSON (JavaScript Object Notation).
 */
namespace json {

/**
 * @brief Type of the value held by a Value object.
 */
enum class ValueType {
    Null = 0,  ///< 'null' value
    Int,       ///< signed integer value
    UInt,      ///< unsigned integer value
    Real,      ///< double value
    String,    ///< UTF-8 string value
    Boolean,   ///< bool value
    Array,     ///< array value (ordered list)
    Object,    ///< object value (collection of name/value pairs).
};

/**
 * @brief Lightweight wrapper to tag static string.
 *
 * Value constructor and ValueType::Object member assignment takes advantage of the
 * StaticString and avoid the cost of string duplication when storing the
 * string or the member name.
 *
 * Example of usage:
 * @code
 * json::Value aValue( StaticString("some text") );
 * json::Value object;
 * static const StaticString code("code");
 * object[code] = 1234;
 * @endcode
 */
class StaticString
{
public:
    /**
     * Wraps a string.
     *
     * The characters are not copied. This object stores only the pointer.
     *
     * @param czString The string to wrap.
     */
    constexpr explicit StaticString(char const* czString) : str_(czString)
    {
    }

    /**
     * Converts to the wrapped string.
     *
     * @return The pointer that the constructor received.
     */
    constexpr
    operator char const*() const
    {
        return str_;
    }

    /**
     * Returns the wrapped string.
     *
     * @return The pointer that the constructor received.
     */
    [[nodiscard]] constexpr char const*
    cStr() const
    {
        return str_;
    }

private:
    char const* str_;
};

/**
 * Compares the characters of two static strings.
 *
 * @param x The first string. It must not wrap a null pointer.
 * @param y The second string. It must not wrap a null pointer.
 * @return True if the two strings hold the same characters.
 */
inline bool
operator==(StaticString x, StaticString y)
{
    return strcmp(x.cStr(), y.cStr()) == 0;
}

/**
 * Compares the characters of a string and of a static string.
 *
 * @param x The string.
 * @param y The static string. It must not wrap a null pointer.
 * @return True if the two strings hold the same characters.
 *
 * @note The comparison stops at the first null character of @p x.
 */
inline bool
operator==(std::string const& x, StaticString y)
{
    return strcmp(x.c_str(), y.cStr()) == 0;
}

/**
 * Compares the characters of a static string and of a string.
 *
 * @param x The static string. It must not wrap a null pointer.
 * @param y The string.
 * @return True if the two strings hold the same characters.
 *
 * @note The comparison stops at the first null character of @p y.
 */
inline bool
operator==(StaticString x, std::string const& y)
{
    return y == x;
}

/**
 * @brief Represents a [JSON](https://www.json.org) value.
 *
 * This class is a discriminated union wrapper that can represent a:
 * - signed integer [range: Value::kMinInt - Value::kMaxInt]
 * - unsigned integer (range: 0 - Value::kMaxUInt)
 * - double
 * - UTF-8 string
 * - boolean
 * - 'null'
 * - an ordered list of Value
 * - collection of name/value pairs (javascript object)
 *
 * The type of the held value is represented by a #ValueType and
 * can be obtained using type().
 *
 * values of an ValueType::Object or ValueType::Array can be accessed using operator[]()
 * methods. Non const methods will automatically create the a ValueType::Null element
 * if it does not exist.
 * The sequence of an ValueType::Array will be automatically resize and initialized
 * with ValueType::Null. resize() can be used to enlarge or truncate an ValueType::Array.
 *
 * The get() methods can be used to obtain a default value in the case the
 * required element does not exist.
 *
 * It is possible to iterate over the list of a ValueType::Object values using
 * the getMemberNames() method.
 */
class Value
{
    friend class ValueIteratorBase;

public:
    using Members = std::vector<std::string>;
    using Iterator = ValueIterator;
    using ConstIterator = ValueConstIterator;
    using UInt = json::UInt;
    using Int = json::Int;
    using ArrayIndex = UInt;

    static Value const kNull;
    static constexpr Int kMinInt = std::numeric_limits<Int>::min();
    static constexpr Int kMaxInt = std::numeric_limits<Int>::max();
    static constexpr UInt kMaxUInt = std::numeric_limits<UInt>::max();

private:
    class CZString
    {
    public:
        enum class DuplicationPolicy { NoDuplication = 0, Duplicate, DuplicateOnCopy };

        /**
         * Constructs the key of an array element.
         *
         * @param index The index of the element. The key holds no name.
         */
        CZString(int index);

        /**
         * Constructs the key of an object member.
         *
         * @param cstr The name of the member.
         * @param allocate The duplication policy. With
         *        DuplicationPolicy::Duplicate the key copies the characters
         *        and owns the copy. With each other policy the key stores
         *        only the pointer.
         */
        CZString(char const* cstr, DuplicationPolicy allocate);

        /**
         * Copies a key.
         *
         * The copy owns a copy of the name when @p other holds a name and its
         * policy is not DuplicationPolicy::NoDuplication. If not, the copy
         * stores the same pointer and the same index as @p other.
         *
         * @param other The key to copy.
         */
        CZString(CZString const& other);

        ~CZString();

        CZString&
        operator=(CZString const& other) = delete;

        /**
         * Orders two keys.
         *
         * @param other The key to compare with.
         * @return If the two keys hold a name, whether the name of this key
         *         sorts before the name of @p other. If not, whether the
         *         number that index() returns is less than that of @p other.
         */
        bool
        operator<(CZString const& other) const;

        /**
         * Compares two keys.
         *
         * @param other The key to compare with.
         * @return If the two keys hold a name, whether the names have the
         *         same characters. If not, whether index() of the two keys
         *         is equal.
         */
        bool
        operator==(CZString const& other) const;

        /**
         * Returns the number that this key stores.
         *
         * @return The stored number. For the key of an array element, it is
         *         the index of the element.
         *
         * @note For the key of an object member, the number is not an index.
         *       It is the duplication policy, as an integer.
         */
        [[nodiscard]] int
        index() const;

        /**
         * Returns the name that this key holds.
         *
         * @return The name of the member, or a null pointer for the key of an
         *         array element.
         */
        [[nodiscard]] char const*
        cStr() const;

        /**
         * Reports whether the number that this key stores is equal to
         * DuplicationPolicy::NoDuplication.
         *
         * @return True for the key of an object member with the policy
         *         DuplicationPolicy::NoDuplication.
         *
         * @note The key of the array element with the index 0 also gives
         *       true, because 0 is the number of
         *       DuplicationPolicy::NoDuplication.
         */
        [[nodiscard]] bool
        isStaticString() const;

    private:
        char const* cstr_;
        int index_;
    };

public:
    using ObjectValues = std::map<CZString, Value>;

public:
    /**
     * @brief Create a default Value of the given type.
     *
     *   This is a very useful constructor.
     *   To create an empty array, pass ValueType::Array.
     *   To create an empty object, pass ValueType::Object.
     *   Another Value can then be set to this one by assignment.
     * This is useful since clear() and resize() will not alter types.
     *
     *        Examples:
     * @code
     * json::Value null_value; // null
     * json::Value arr_value(json::ValueType::Array); // []
     * json::Value obj_value(json::ValueType::Object); // {}
     * @endcode
     *
     * @param type The type of the new value.
     */
    Value(ValueType type = ValueType::Null);

    /**
     * Constructs a signed integer value.
     *
     * @param value The number to hold.
     */
    Value(Int value);

    /**
     * Constructs an unsigned integer value.
     *
     * @param value The number to hold.
     */
    Value(UInt value);

    /**
     * Constructs a real value.
     *
     * @param value The number to hold.
     */
    Value(double value);

    /**
     * Constructs a string value from a null-terminated string.
     *
     * The characters are copied, so the string need not outlive the call.
     *
     * @param value The characters to copy. A null pointer gives the empty
     *        string.
     */
    Value(char const* value);

    /**
     * Constructs a string value that holds the text of a number.
     *
     * @param value The number. The value holds the result of `to_string`.
     */
    Value(xrpl::Number const& value);

    /**
     * @brief Constructs a value from a static string.
     *
     * Like other value string constructor but do not duplicate the string for
     * internal storage. The given string must remain alive after the call to
     * this
     * constructor.
     * Example of usage:
     * @code
     * json::Value aValue( StaticString("some text") );
     * @endcode
     *
     * @param value The static string. Its characters are not copied.
     */
    Value(StaticString const& value);

    /**
     * @brief Constructs a value from a string.
     *
     * The characters are copied, so the string need not outlive the call.
     *
     * @param value The characters to copy.
     */
    Value(std::string const& value);

    /**
     * @brief Constructs a value from a string view.
     *
     * The characters are copied, so the view need not outlive the call and need
     * not end in a null character.
     *
     * @param value The characters to copy.
     */
    Value(std::string_view value);

    /**
     * Constructs a boolean value.
     *
     * @param value The boolean to hold.
     */
    Value(bool value);

    /**
     * Copies a value.
     *
     * @param other The value to copy.
     */
    Value(Value const& other);
    ~Value();

    /**
     * Replaces the content of this value with a copy of a value.
     *
     * @param other The value to copy.
     * @return This value.
     */
    Value&
    operator=(Value const& other);

    /**
     * Replaces the content of this value with the content of a value.
     *
     * @param other The value to move from. It becomes null, unless it is
     *        this value.
     * @return This value.
     */
    Value&
    operator=(Value&& other);

    /**
     * Takes the content of a value.
     *
     * @param other The value to move from. It becomes null.
     */
    Value(Value&& other) noexcept;

    /**
     * Swap values.
     *
     * @param other The value to exchange the type and the content with.
     */
    void
    swap(Value& other) noexcept;

    /**
     * Returns the type of the held value.
     *
     * @return The type.
     */
    [[nodiscard]] ValueType
    type() const;

    /**
     * Returns the characters of a string value.
     *
     * @return The characters, or a null pointer for a string value that holds
     *         a null pointer.
     * @pre type() is ValueType::String
     */
    [[nodiscard]] char const*
    asCString() const;

    /**
     * Returns the unquoted string value.
     *
     * @return The text. Null gives the empty string, a boolean gives `true`
     *         or `false`, and a number gives the result of `std::to_string`.
     * @throws json::Error if the value is an array or an object.
     */
    [[nodiscard]] std::string
    asString() const;

    /**
     * Returns the value as a signed integer.
     *
     * @return The number. Null gives 0, a boolean gives 0 or 1, a real number
     *         loses its fraction, and a string is parsed.
     * @throws json::Error if the value is an array or an object, an unsigned
     *         integer that is not below kMaxInt, or a real number outside of
     *         the range of kMinInt to kMaxInt.
     * @throws beast::BadLexicalCast if the value is a string that does not
     *         parse as an `int`.
     */
    [[nodiscard]] Int
    asInt() const;

    /**
     * Returns the value as an unsigned integer.
     *
     * @return The number. Null gives 0, a boolean gives 0 or 1, a real number
     *         loses its fraction, and a string is parsed.
     * @throws json::Error if the value is an array or an object, a negative
     *         signed integer, or a real number outside of the range of 0 to
     *         kMaxUInt.
     * @throws beast::BadLexicalCast if the value is a string that does not
     *         parse as an `unsigned int`.
     */
    [[nodiscard]] UInt
    asUInt() const;

    /**
     * Returns the value as a real number.
     *
     * @return The number. Null gives 0.0 and a boolean gives 0.0 or 1.0.
     * @throws json::Error if the value is a string, an array or an object.
     */
    [[nodiscard]] double
    asDouble() const;

    /**
     * Returns the value as a boolean.
     *
     * @return The boolean of a boolean value. For a number, whether it is not
     *         zero. For a string, an array or an object, whether it is not
     *         empty. False for null.
     */
    [[nodiscard]] bool
    asBool() const;

    /**
     * Correct absolute value from int or unsigned int
     *
     * @return The absolute value of the number. Null gives 0, a boolean gives
     *         0 or 1, a real number loses its fraction, and a string is parsed
     *         as a 64-bit signed integer.
     * @throws json::Error if the value is an array or an object, or a real
     *         number or a string with an absolute value above kMaxUInt.
     * @throws beast::BadLexicalCast if the value is a string that does not
     *         parse as a 64-bit signed integer.
     */
    [[nodiscard]] UInt
    asAbsUInt() const;

    /**
     * isNull() tests to see if this field is null.  Don't use this method to
     * test for emptiness: use empty().
     *
     * @return True if the type is ValueType::Null.
     */
    [[nodiscard]] bool
    isNull() const;

    /**
     * Reports whether this value is a boolean.
     *
     * @return True if the type is ValueType::Boolean.
     */
    [[nodiscard]] bool
    isBool() const;

    /**
     * Reports whether this value is a signed integer.
     *
     * @return True if the type is ValueType::Int.
     */
    [[nodiscard]] bool
    isInt() const;

    /**
     * Reports whether this value is an unsigned integer.
     *
     * @return True if the type is ValueType::UInt.
     */
    [[nodiscard]] bool
    isUInt() const;

    /**
     * Reports whether this value is a signed integer, an unsigned integer or
     * a boolean.
     *
     * @return True if the type is ValueType::Int, ValueType::UInt or
     *         ValueType::Boolean.
     */
    [[nodiscard]] bool
    isIntegral() const;

    /**
     * Reports whether this value is a real number.
     *
     * @return True if the type is ValueType::Real.
     */
    [[nodiscard]] bool
    isDouble() const;

    /**
     * Reports whether this value is a number or a boolean.
     *
     * @return True if isIntegral() or isDouble() is true.
     */
    [[nodiscard]] bool
    isNumeric() const;

    /**
     * Reports whether this value is a string.
     *
     * @return True if the type is ValueType::String.
     */
    [[nodiscard]] bool
    isString() const;

    /**
     * Reports whether this value is an array.
     *
     * @return True if the type is ValueType::Array.
     */
    [[nodiscard]] bool
    isArray() const;

    /**
     * Reports whether this value is an array or null.
     *
     * @return True if the type is ValueType::Array or ValueType::Null.
     */
    [[nodiscard]] bool
    isArrayOrNull() const;

    /**
     * Reports whether this value is an object.
     *
     * @return True if the type is ValueType::Object.
     */
    [[nodiscard]] bool
    isObject() const;

    /**
     * Reports whether this value is an object or null.
     *
     * @return True if the type is ValueType::Object or ValueType::Null.
     */
    [[nodiscard]] bool
    isObjectOrNull() const;

    /**
     * Reports whether this value converts to a type.
     *
     * - Null converts to each type.
     * - A value converts to its own type.
     * - A number or a boolean converts to ValueType::Real, ValueType::String
     *   and ValueType::Boolean. It converts to ValueType::Int and to
     *   ValueType::UInt when the number is in the range of that type. A real
     *   number converts to ValueType::Int whatever its fraction. It converts to
     *   ValueType::UInt only when its distance from the nearest integer is
     *   less than std::numeric_limits<double>::epsilon(), so a value such as
     *   1e-20 converts.
     * - A value converts to ValueType::Null when it is the number 0, false,
     *   an empty string, an empty array or an empty object.
     *
     * @param other The type to convert to.
     * @return True if one of these rules permits the conversion.
     *
     * @note These rules are not the rules of the conversion functions. For
     *       example, asInt() parses a string, but a string does not convert
     *       to ValueType::Int here.
     */
    [[nodiscard]] bool
    isConvertibleTo(ValueType other) const;

    /**
     * Number of values in array or object
     *
     * @return The number of members of an object. For an array, the highest
     *         index plus 1, or 0 when it is empty. 0 for each other type.
     */
    [[nodiscard]] UInt
    size() const;

    /**
     * Returns false if this is an empty array, empty object, empty string,
     * or null.
     *
     * @return True for each other value.
     *
     * @note The number 0 and the boolean false give true. asBool() gives
     *       false for them.
     */
    explicit
    operator bool() const;

    /**
     * Remove all object members and array elements.
     * @pre type() is ValueType::Array, ValueType::Object, or ValueType::Null
     * @post type() is unchanged
     */
    void
    clear();

    /**
     * Access an array element (zero based index ).
     * If the array has no element at index, a null element is inserted at
     * index. size() then returns at least index+1. (You may need to say
     * 'value[0u]' to get your compiler to distinguish
     *  this from the operator[] which takes a string.)
     *
     * @param index The index of the element.
     * @return The element. A null value becomes an array first.
     * @pre type() is ValueType::Array or ValueType::Null
     */
    Value&
    operator[](UInt index);

    /**
     * Access an array element (zero based index )
     * (You may need to say 'value[0u]' to get your compiler to distinguish
     *  this from the operator[] which takes a string.)
     *
     * @param index The index of the element.
     * @return The element, or kNull when the array has no element at
     *         @p index or when this value is null.
     * @pre type() is ValueType::Array or ValueType::Null
     */
    Value const&
    operator[](UInt index) const;

    /**
     * If the array has an element at index, returns a copy of it, otherwise
     * returns defaultValue.
     *
     * @param index The index of the element.
     * @param defaultValue The value to return when there is no element.
     * @return A copy of the element or of @p defaultValue.
     * @pre type() is ValueType::Array or ValueType::Null
     */
    [[nodiscard]] Value
    get(UInt index, Value const& defaultValue) const;

    /**
     * Return true if index < size().
     *
     * @param index The index to test.
     * @return True if @p index is less than size().
     */
    [[nodiscard]] bool
    isValidIndex(UInt index) const;

    /**
     * @brief Append value to array at the end.
     *
     * Equivalent to jsonvalue[jsonvalue.size()] = value;
     *
     * @param value The value to copy into the new element.
     * @return The new element.
     * @pre type() is ValueType::Array or ValueType::Null
     */
    Value&
    append(Value const& value);

    /**
     * Appends a value to the end of the array and takes its content.
     *
     * @param value The value to move into the new element. It becomes null.
     * @return The new element.
     * @pre type() is ValueType::Array or ValueType::Null
     */
    Value&
    append(Value&& value);

    /**
     * Access an object value by name, create a null member if it does not
     * exist.
     *
     * @param key The name of the member.
     * @return The member. A null value becomes an object first.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value&
    operator[](char const* key);

    /**
     * Access an object value by name, returns null if there is no member with
     * that name.
     *
     * @param key The name of the member.
     * @return The member, or kNull when there is none or when this value is
     *         null.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value const&
    operator[](char const* key) const;

    /**
     * Access an object value by name, create a null member if it does not
     * exist.
     *
     * @param key The name of the member.
     * @return The member. A null value becomes an object first.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value&
    operator[](std::string const& key);

    /**
     * Access an object value by name, returns null if there is no member with
     * that name.
     *
     * @param key The name of the member.
     * @return The member, or kNull when there is none or when this value is
     *         null.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value const&
    operator[](std::string const& key) const;

    /**
     * @brief Access an object value by name, create a null member if it does
     * not exist.
     *
     * If the object as no entry for that name, then the member name used to
     * store
     * the new entry is not duplicated.
     * Example of use:
     * @code
     * json::Value object;
     * static const StaticString code("code");
     * object[code] = 1234;
     * @endcode
     *
     * @param key The name of the member. A new member stores the pointer.
     * @return The member. A null value becomes an object first.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value&
    operator[](StaticString const& key);

    /**
     * Access an object value by name, returns null if there is no member with
     * that name.
     *
     * @param key The name of the member.
     * @return The member, or kNull when there is none or when this value is
     *         null.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value const&
    operator[](StaticString const& key) const;

    /**
     * Return the member named key if it exist, defaultValue otherwise.
     *
     * @param key The name of the member.
     * @param defaultValue The value to return when there is no member.
     * @return A copy of the member or of @p defaultValue.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value
    get(char const* key, Value const& defaultValue) const;

    /**
     * Return the member named key if it exist, defaultValue otherwise.
     *
     * @param key The name of the member.
     * @param defaultValue The value to return when there is no member.
     * @return A copy of the member or of @p defaultValue.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    [[nodiscard]] Value
    get(std::string const& key, Value const& defaultValue) const;

    /**
     * @brief Remove and return the named member.
     *
     * Do nothing if it did not exist.
     * @param key The name of the member.
     * @return the removed Value, or null.
     * @pre type() is ValueType::Object or ValueType::Null
     * @post type() is unchanged
     */
    Value
    removeMember(char const* key);

    /**
     * Same as removeMember(const char*)
     *
     * @param key The name of the member.
     * @return The removed value, or null when there was no member.
     */
    Value
    removeMember(std::string const& key);

    /**
     * Return true if the object has a member named key.
     *
     * @param key The name of the member.
     * @return True if this value is an object that has the member.
     */
    bool
    isMember(char const* key) const;

    /**
     * Return true if the object has a member named key.
     *
     * @param key The name of the member.
     * @return True if this value is an object that has the member.
     */
    [[nodiscard]] bool
    isMember(std::string const& key) const;

    /**
     * Return true if the object has a member named key.
     *
     * @param key The name of the member.
     * @return True if this value is an object that has the member.
     */
    [[nodiscard]] bool
    isMember(StaticString const& key) const;

    /**
     * @brief Return a list of the member names.
     *
     * If null, return an empty list.
     * @pre type() is ValueType::Object or ValueType::Null
     * @post if type() was ValueType::Null, it remains ValueType::Null
     * @return The names of the members, in the order of the object.
     */
    [[nodiscard]] Members
    getMemberNames() const;

    /**
     * Writes this value as JSON text with StyledWriter.
     *
     * @return The text.
     */
    [[nodiscard]] std::string
    toStyledString() const;

    /**
     * Returns an iterator to the first element of an array or to the first
     * member of an object.
     *
     * @return The iterator. For each other type, an iterator that is equal to
     *         end().
     */
    [[nodiscard]] ConstIterator
    begin() const;

    /**
     * Returns an iterator past the last element of an array or past the last
     * member of an object.
     *
     * @return The iterator. For each other type, an iterator that is equal to
     *         begin().
     */
    [[nodiscard]] ConstIterator
    end() const;

    /**
     * Returns an iterator to the first element of an array or to the first
     * member of an object.
     *
     * @return The iterator. For each other type, an iterator that is equal to
     *         end().
     */
    Iterator
    begin();

    /**
     * Returns an iterator past the last element of an array or past the last
     * member of an object.
     *
     * @return The iterator. For each other type, an iterator that is equal to
     *         begin().
     */
    Iterator
    end();

    friend bool
    operator==(Value const& x, Value const& y);
    friend bool
    operator<(Value const& x, Value const& y);

private:
    /**
     * Finds a member of an object, and adds a null member when there is none.
     *
     * @param key The name of the member.
     * @param isStatic True if a new member stores the pointer @p key. False
     *        if a new member stores a copy of the name.
     * @return The member. A null value becomes an object first.
     * @pre type() is ValueType::Object or ValueType::Null
     */
    Value&
    resolveReference(char const* key, bool isStatic);

private:
    union ValueHolder
    {
        Int intVal;
        UInt uintVal;
        double realVal;
        bool boolVal;
        char* stringVal;
        ObjectValues* mapVal{nullptr};
    } value_;
    ValueType type_ : 8;
    int allocated_ : 1 {};  // Notes: if declared as bool, bitfield is useless.
};

/**
 * Converts a number to JSON.
 *
 * @param number The number.
 * @return A string value that holds the result of `to_string`.
 */
inline Value
toJson(xrpl::Number const& number)
{
    return to_string(number);
}

/**
 * Compares two values.
 *
 * A signed integer and an unsigned integer are equal when they hold the same
 * number. Each other pair of values with different types is not equal. Two
 * strings are equal when they hold the same characters. Two arrays or two
 * objects are equal when they have the same members with equal values.
 *
 * @param x The first value.
 * @param y The second value.
 * @return True if the two values are equal.
 *
 * @note A string value that Value(ValueType::String) made holds a null
 *       pointer. It is equal only to another such value, and not to a value
 *       that holds the empty string.
 */
bool
operator==(Value const& x, Value const& y);

/**
 * Compares a value with the characters of a string, in place.
 *
 * Any right-hand side that converts to a string view takes this path: a
 * literal, a `char const*`, a `std::string` or a view. Deduction matches each
 * exactly, ahead of its conversion to a Value. A `0` deduces as `int`, which no
 * view accepts, and `nullptr` is excluded, so both compare through Value like
 * every other type.
 *
 * @tparam T A type that converts to `std::string_view`, except
 *           `std::nullptr_t`.
 * @param value The value to compare.
 * @param text The characters to compare it against. A null pointer reads as
 *             empty text.
 * @return Whether `value` is a string whose characters, up to its first null
 *         character, are exactly `text`.
 */
template <class T>
    requires std::convertible_to<T const&, std::string_view> && (!std::same_as<T, std::nullptr_t>)
bool
operator==(Value const& value, T const& text)
{
    if (!value.isString())
        return false;

    // A string value holding a null pointer equals no text, not even the empty one.
    char const* const s = value.asCString();
    if (s == nullptr)
        return false;

    // A null pointer names no characters, as it does when it builds a Value.
    if constexpr (std::is_pointer_v<T>)
    {
        if (text == nullptr)
            return std::string_view{s}.empty();
    }
    return std::string_view{s} == std::string_view{text};
}

/**
 * Orders two values.
 *
 * Values with different types sort in the order of ValueType, except that a
 * signed integer and an unsigned integer sort by their numbers. Values with
 * the same type sort by their content. An array or an object with fewer
 * members sorts first.
 *
 * @param x The first value.
 * @param y The second value.
 * @return True if @p x sorts before @p y.
 */
bool
operator<(Value const& x, Value const& y);

/**
 * Orders two values. See operator<(Value const&, Value const&).
 *
 * @param x The first value.
 * @param y The second value.
 * @return True if @p y does not sort before @p x.
 */
inline bool
operator<=(Value const& x, Value const& y)
{
    return !(y < x);
}

/**
 * Orders two values. See operator<(Value const&, Value const&).
 *
 * @param x The first value.
 * @param y The second value.
 * @return True if @p y sorts before @p x.
 */
inline bool
operator>(Value const& x, Value const& y)
{
    return y < x;
}

/**
 * Orders two values. See operator<(Value const&, Value const&).
 *
 * @param x The first value.
 * @param y The second value.
 * @return True if @p x does not sort before @p y.
 */
inline bool
operator>=(Value const& x, Value const& y)
{
    return !(x < y);
}

/**
 * @brief Experimental do not use: Allocator to customize member name and
 * string value memory management done by Value.
 *
 * - makeMemberName() and releaseMemberName() are called to respectively
 * duplicate and free an json::ValueType::Object member name.
 * - duplicateStringValue() and releaseStringValue() are called similarly to
 *   duplicate and free a json::ValueType::String value.
 */
class ValueAllocator
{
public:
    static constexpr auto kUnknown = (unsigned)-1;

    virtual ~ValueAllocator() = default;

    /**
     * Copies the name of an object member.
     *
     * @param memberName The name to copy.
     * @return The copy. Release it with releaseMemberName().
     */
    virtual char*
    makeMemberName(char const* memberName) = 0;

    /**
     * Releases a name that makeMemberName() returned.
     *
     * @param memberName The name to release.
     */
    virtual void
    releaseMemberName(char* memberName) = 0;

    /**
     * Copies the characters of a string value.
     *
     * @param value The characters to copy.
     * @param length The number of characters to copy, or kUnknown to copy up
     *        to the first null character.
     * @return The copy. Release it with releaseStringValue().
     */
    virtual char*
    duplicateStringValue(char const* value, unsigned int length = kUnknown) = 0;

    /**
     * Releases characters that duplicateStringValue() returned.
     *
     * @param value The characters to release.
     */
    virtual void
    releaseStringValue(char* value) = 0;
};

/**
 * @brief base class for Value iterators.
 */
class ValueIteratorBase
{
public:
    using IteratorCategory = std::bidirectional_iterator_tag;
    using SizeT = unsigned int;
    using DifferenceType = int;
    using SelfType = ValueIteratorBase;

    /**
     * Constructs an iterator that has no position. Value::begin() and
     * Value::end() return one for a value that is not an array and not an
     * object. Two such iterators are equal.
     */
    ValueIteratorBase();

    /**
     * Constructs an iterator at a position in the members of a value.
     *
     * @param current The position.
     */
    explicit ValueIteratorBase(Value::ObjectValues::iterator const& current);

    /**
     * Compares two iterators.
     *
     * @param other The iterator to compare with.
     * @return The result of isEqual().
     */
    bool
    operator==(SelfType const& other) const
    {
        return isEqual(other);
    }

    /**
     * Return either the index or the member name of the referenced value as a
     * Value.
     *
     * @return An integer value for an array element. A string value for an
     *         object member.
     */
    [[nodiscard]] Value
    key() const;

    /**
     * Return the index of the referenced Value. -1 if it is not an
     * ValueType::Array.
     *
     * @return The index of an array element, or `UInt(-1)` for an object
     *         member.
     */
    [[nodiscard]] UInt
    index() const;

    /**
     * Return the member name of the referenced Value. "" if it is not an
     * ValueType::Object.
     *
     * @return The name of an object member, or the empty string for an array
     *         element.
     */
    [[nodiscard]] char const*
    memberName() const;

protected:
    /**
     * Returns the value at the position of this iterator.
     *
     * @return The value.
     */
    [[nodiscard]] Value&
    deref() const;

    /**
     * Moves this iterator to the next position.
     */
    void
    increment();

    /**
     * Moves this iterator to the previous position.
     */
    void
    decrement();

    /**
     * Counts the positions from this iterator to an iterator.
     *
     * @param other The iterator to count to.
     * @return The number of increments that take this iterator to @p other.
     *         0 when the two iterators have no position.
     */
    [[nodiscard]] DifferenceType
    computeDistance(SelfType const& other) const;

    /**
     * Compares two iterators.
     *
     * @param other The iterator to compare with.
     * @return If this iterator has no position, whether @p other has none.
     *         If not, whether the two positions are equal.
     */
    [[nodiscard]] bool
    isEqual(SelfType const& other) const;

    /**
     * Copies the position of an iterator.
     *
     * @param other The iterator to copy the position of.
     *
     * @note The function does not copy whether @p other has a position.
     */
    void
    copy(SelfType const& other);

private:
    Value::ObjectValues::iterator current_;
    // Indicates that iterator is for a null value.
    bool isNull_;
};

/**
 * @brief const iterator for object and array value.
 */
class ValueConstIterator : public ValueIteratorBase
{
    friend class Value;

public:
    using SizeT = unsigned int;
    using DifferenceType = int;
    using ValueType = Value const;
    using Reference = Value const&;
    using Pointer = Value const*;

    // Required by std::iterator_traits.
    // NOLINTBEGIN(readability-identifier-naming)
    using difference_type = DifferenceType;
    using value_type = ValueType;
    // NOLINTEND(readability-identifier-naming)
    using SelfType = ValueConstIterator;

    ValueConstIterator() = default;
    ValueConstIterator(ValueConstIterator const& other) = default;

private:
    /**
     * @internal Use by Value to create an iterator.
     *
     * @param current The position in the members of the value.
     */
    explicit ValueConstIterator(Value::ObjectValues::iterator const& current);

public:
    /**
     * Copies the position of an iterator.
     *
     * @param other The iterator to copy the position of.
     * @return This iterator.
     *
     * @note The function does not copy whether @p other has a position.
     */
    SelfType&
    operator=(SelfType const& other);

    /**
     * Moves this iterator to the next position.
     *
     * @return A copy of this iterator from before the move.
     */
    SelfType
    operator++(int)
    {
        SelfType const temp(*this);
        ++*this;
        return temp;
    }

    /**
     * Moves this iterator to the previous position.
     *
     * @return A copy of this iterator from before the move.
     */
    SelfType
    operator--(int)
    {
        SelfType const temp(*this);
        --*this;
        return temp;
    }

    /**
     * Moves this iterator to the previous position.
     *
     * @return This iterator.
     */
    SelfType&
    operator--()
    {
        decrement();
        return *this;
    }

    /**
     * Moves this iterator to the next position.
     *
     * @return This iterator.
     */
    SelfType&
    operator++()
    {
        increment();
        return *this;
    }

    /**
     * Returns the value at the position of this iterator.
     *
     * @return The value.
     */
    Reference
    operator*() const
    {
        return deref();
    }
};

/**
 * @brief Iterator for object and array value.
 */
class ValueIterator : public ValueIteratorBase
{
    friend class Value;

public:
    using SizeT = unsigned int;
    using DifferenceType = int;
    using ValueType = Value;
    using Reference = Value&;
    using Pointer = Value*;

    // Required by std::iterator_traits.
    // NOLINTBEGIN(readability-identifier-naming)
    using difference_type = DifferenceType;
    using value_type = ValueType;
    // NOLINTEND(readability-identifier-naming)
    using SelfType = ValueIterator;

    ValueIterator() = default;

    /**
     * Constructs an iterator at the position of a const iterator.
     *
     * @param other The iterator to copy.
     */
    ValueIterator(ValueConstIterator const& other);

    /**
     * Copies an iterator.
     *
     * @param other The iterator to copy.
     */
    ValueIterator(ValueIterator const& other);

private:
    /**
     * @internal Use by Value to create an iterator.
     *
     * @param current The position in the members of the value.
     */
    explicit ValueIterator(Value::ObjectValues::iterator const& current);

public:
    /**
     * Copies the position of an iterator.
     *
     * @param other The iterator to copy the position of.
     * @return This iterator.
     *
     * @note The function does not copy whether @p other has a position.
     */
    SelfType&
    operator=(SelfType const& other);

    /**
     * Moves this iterator to the next position.
     *
     * @return A copy of this iterator from before the move.
     */
    SelfType
    operator++(int)
    {
        SelfType const temp(*this);
        ++*this;
        return temp;
    }

    /**
     * Moves this iterator to the previous position.
     *
     * @return A copy of this iterator from before the move.
     */
    SelfType
    operator--(int)
    {
        SelfType const temp(*this);
        --*this;
        return temp;
    }

    /**
     * Moves this iterator to the previous position.
     *
     * @return This iterator.
     */
    SelfType&
    operator--()
    {
        decrement();
        return *this;
    }

    /**
     * Moves this iterator to the next position.
     *
     * @return This iterator.
     */
    SelfType&
    operator++()
    {
        increment();
        return *this;
    }

    /**
     * Returns the value at the position of this iterator.
     *
     * @return The value.
     */
    Reference
    operator*() const
    {
        return deref();
    }
};

}  // namespace json
