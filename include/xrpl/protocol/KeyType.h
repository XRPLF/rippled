#pragma once

#include <optional>
#include <string>

namespace xrpl {

enum class KeyType {
#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM

// NOLINTBEGIN(readability-trailing-comma) each row of the macro ends with a comma
#define KEY_ALGORITHM(type, value, ...) type = value,

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#pragma pop_macro("KEY_ALGORITHM")
    // NOLINTEND(readability-trailing-comma)
};

inline std::optional<KeyType>
keyTypeFromString(std::string const& s)
{
#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM

#define KEY_ALGORITHM(type, value, name, ...) \
    if (s == name)                            \
        return KeyType::type;

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#pragma pop_macro("KEY_ALGORITHM")

    return {};
}

inline char const*
to_string(KeyType type)
{
#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM

#define KEY_ALGORITHM(type_, value, name, ...) \
    if (type == KeyType::type_)                \
        return name;

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#pragma pop_macro("KEY_ALGORITHM")

    return "INVALID";
}

template <class Stream>
inline Stream&
operator<<(Stream& s, KeyType type)
{
    return s << to_string(type);
}

}  // namespace xrpl
