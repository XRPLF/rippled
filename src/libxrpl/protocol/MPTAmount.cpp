#include <xrpl/protocol/MPTAmount.h>

#include <xrpl/basics/MathUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Rules.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <cstdint>
#include <limits>
#include <stdexcept>

namespace xrpl {

MPTAmount&
MPTAmount::operator+=(MPTAmount const& other)
{
    if (auto const result = checkedAdd(value_, other.value()))
    {
        value_ = *result;
        return *this;
    }
    if (isFeatureEnabled(fixCleanup3_5_0, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("MPTAmount::operator+= overflow");
    value_ += other.value();
    return *this;
}

MPTAmount&
MPTAmount::operator-=(MPTAmount const& other)
{
    if (auto const result = checkedSub(value_, other.value()))
    {
        value_ = *result;
        return *this;
    }
    if (isFeatureEnabled(fixCleanup3_5_0, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("MPTAmount::operator-= overflow");
    value_ -= other.value();
    return *this;
}

MPTAmount
MPTAmount::operator-() const
{
    return MPTAmount{-value_};
}

bool
MPTAmount::operator==(MPTAmount const& other) const
{
    return value_ == other.value_;
}

bool
MPTAmount::operator==(value_type other) const
{
    return value_ == other;
}

bool
MPTAmount::operator<(MPTAmount const& other) const
{
    return value_ < other.value_;
}

MPTAmount
MPTAmount::minPositiveAmount()
{
    return MPTAmount{1};
}

MPTAmount
mulRatio(MPTAmount const& amt, std::uint32_t num, std::uint32_t den, bool roundUp)
{
    using namespace boost::multiprecision;

    if (den == 0u)
        Throw<std::runtime_error>("division by zero");

    int128_t const amt128(amt.value());
    auto const neg = amt.value() < 0;
    auto const m = amt128 * num;
    auto r = m / den;
    if (m % den)
    {
        if (!neg && roundUp)
            r += 1;
        if (neg && !roundUp)
            r -= 1;
    }
    if (r > std::numeric_limits<MPTAmount::value_type>::max())
        Throw<std::overflow_error>("MPT mulRatio overflow");
    // Without the amendment, convert_to() clamps the result to the minimum.
    if (r < std::numeric_limits<MPTAmount::value_type>::min() &&
        isFeatureEnabled(fixLendingProtocolV1_2, /*resultIfNoRules*/ true))
        Throw<std::overflow_error>("MPT mulRatio overflow");
    return MPTAmount(r.convert_to<MPTAmount::value_type>());
}

}  // namespace xrpl
