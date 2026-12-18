#include <xrpl/protocol/detail/MulRatio.h>

#include <xrpl/basics/contract.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Rules.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <limits>
#include <stdexcept>

namespace xrpl::detail {

std::int64_t
mulRatioInt64(
    std::int64_t value,
    std::uint32_t num,
    std::uint32_t den,
    bool roundUp,
    char const* overflowMsg)
{
    using namespace boost::multiprecision;

    if (den == 0u)
        Throw<std::runtime_error>("division by zero");

    int128_t const value128(value);
    auto const neg = value < 0;
    auto const m = value128 * num;
    auto r = m / den;
    if (m % den)
    {
        if (!neg && roundUp)
            r += 1;
        if (neg && !roundUp)
            r -= 1;
    }
    if (r > std::numeric_limits<std::int64_t>::max())
        Throw<std::overflow_error>(overflowMsg);
    // Without the amendment, convert_to() clamps the result to the minimum.
    if (r < std::numeric_limits<std::int64_t>::min() &&
        isFeatureEnabled(fixLendingProtocolV1_2, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>(overflowMsg);
    return r.convert_to<std::int64_t>();
}

}  // namespace xrpl::detail
