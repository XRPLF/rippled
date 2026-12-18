#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <type_traits>

namespace xrpl {

namespace detail {

consteval std::array<std::array<char, 2>, 256>
makeHexPairTable()
{
    constexpr char kDigits[] = "0123456789ABCDEF";
    std::array<std::array<char, 2>, 256> table{};
    for (std::size_t i = 0; i < 256; ++i)
    {
        table[i][0] = kDigits[(i >> 4) & 0x0F];
        table[i][1] = kDigits[i & 0x0F];
    }
    return table;
}

inline constexpr auto kHexPairTable = makeHexPairTable();

}  // namespace detail

template <class FwdIt>
std::string
strHex(FwdIt begin, FwdIt end)
{
    static_assert(
        std::is_convertible_v<
            typename std::iterator_traits<FwdIt>::iterator_category,
            std::forward_iterator_tag>,
        "FwdIt must be a forward iterator");
    auto const count = static_cast<std::size_t>(std::distance(begin, end));
    std::string result(2 * count, '\0');
    using ValueType = typename std::iterator_traits<FwdIt>::value_type;
    using UnsignedType = std::make_unsigned_t<ValueType>;
    constexpr std::size_t kBytesPerElem = sizeof(ValueType);

    if constexpr (kBytesPerElem > 1)
    {
        result.resize(count * kBytesPerElem * 2);
    }

    char* out = result.data();
    for (auto it = begin; it != end; ++it)
    {
        if constexpr (kBytesPerElem == 1)
        {
            auto const byte = static_cast<std::uint8_t>(*it);
            auto const& pair = detail::kHexPairTable[byte];
            out[0] = pair[0];
            out[1] = pair[1];
            out += 2;
        }
        else
        {
            auto const val = static_cast<UnsignedType>(*it);
            for (std::size_t i = kBytesPerElem; i > 0; --i)
            {
                auto const byte =
                    static_cast<std::uint8_t>((val >> ((i - 1) * 8)) & 0xFFu);
                auto const& pair = detail::kHexPairTable[byte];
                out[0] = pair[0];
                out[1] = pair[1];
                out += 2;
            }
        }
    }
    return result;
}

template <class T, class = decltype(std::declval<T>().begin())>
std::string
strHex(T const& from)
{
    return strHex(from.begin(), from.end());
}

}  // namespace xrpl
