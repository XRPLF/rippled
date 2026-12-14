#include <xrpl/protocol/XRPAmount.h>

#include <xrpl/basics/MathUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Rules.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <limits>
#include <stdexcept>

namespace xrpl {

XRPAmount&
XRPAmount::operator+=(value_type const& rhs)
{
    if (auto const result = checkedAdd(drops_, rhs))
    {
        drops_ = *result;
        return *this;
    }
    if (isFeatureEnabled(fixCleanup3_5_0, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("XRPAmount::operator+= overflow");
    drops_ += rhs;
    return *this;
}

XRPAmount&
XRPAmount::operator-=(value_type const& rhs)
{
    if (auto const result = checkedSub(drops_, rhs))
    {
        drops_ = *result;
        return *this;
    }
    if (isFeatureEnabled(fixCleanup3_5_0, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("XRPAmount::operator-= overflow");
    drops_ -= rhs;
    return *this;
}

XRPAmount&
XRPAmount::operator*=(value_type const& rhs)
{
    if (auto const result = checkedMul(drops_, rhs))
    {
        drops_ = *result;
        return *this;
    }
    if (isFeatureEnabled(fixCleanup3_5_0, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("XRPAmount::operator*= overflow");
    drops_ *= rhs;
    return *this;
}

XRPAmount
mulRatio(XRPAmount const& amt, std::uint32_t num, std::uint32_t den, bool roundUp)
{
    using namespace boost::multiprecision;

    if (den == 0u)
        Throw<std::runtime_error>("division by zero");

    int128_t const amt128(amt.drops());
    auto const neg = amt.drops() < 0;
    auto const m = amt128 * num;
    auto r = m / den;
    if (m % den)
    {
        if (!neg && roundUp)
            r += 1;
        if (neg && !roundUp)
            r -= 1;
    }
    if (r > std::numeric_limits<XRPAmount::value_type>::max())
        Throw<std::overflow_error>("XRP mulRatio overflow");
    // Without the amendment, convert_to() clamps the result to the minimum.
    if (r < std::numeric_limits<XRPAmount::value_type>::min() &&
        isFeatureEnabled(fixLendingProtocolV1_2, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("XRP mulRatio overflow");
    return XRPAmount(r.convert_to<XRPAmount::value_type>());
}

}  // namespace xrpl
