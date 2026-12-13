#pragma once

#include <gtest/gtest.h>

#include <ostream>
#include <string>
#include <string_view>
#include <tuple>

namespace xrpl::test {

/**
 * A value of a list with its name for the name of a test case.
 */
template <class T>
struct Named
{
    T value;
    std::string_view name;

    /**
     * Writes the name, which gtest shows as the parameter of a failed case.
     *
     * @param os The stream to write to.
     * @param named The value to write.
     * @return The stream.
     */
    friend std::ostream&
    operator<<(std::ostream& os, Named const& named)
    {
        return os << named.name;
    }
};

/**
 * The name generator of a value-parameterized test whose parameter has a
 * member `name`, or is a tuple of such parameters.
 */
struct CaseName
{
    /**
     * Names a case by its parameter.
     *
     * @param info The case.
     * @return The name of the parameter.
     */
    template <class T>
    [[nodiscard]] std::string
    operator()(::testing::TestParamInfo<T> const& info) const
    {
        return std::string{info.param.name};
    }

    /**
     * Names a case by the parts of its parameter.
     *
     * @param info The case.
     * @return The names of the parts, joined by `_`.
     */
    template <class... Ts>
    [[nodiscard]] std::string
    operator()(::testing::TestParamInfo<std::tuple<Ts...>> const& info) const
    {
        std::string joined;
        auto const add = [&joined](std::string_view name) {
            if (!joined.empty())
                joined += '_';
            joined += name;
        };
        std::apply([&add](auto const&... part) { (add(part.name), ...); }, info.param);
        return joined;
    }
};

}  // namespace xrpl::test
