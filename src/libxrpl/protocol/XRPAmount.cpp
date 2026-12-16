#include <xrpl/protocol/XRPAmount.h>

#include <xrpl/basics/MathUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/detail/MulRatio.h>

#include <cstdint>
#include <stdexcept>
#include <type_traits>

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
    static_assert(std::is_same_v<XRPAmount::value_type, std::int64_t>);
    return XRPAmount(
        detail::mulRatioInt64(amt.drops(), num, den, roundUp, "XRP mulRatio overflow"));
}

}  // namespace xrpl
