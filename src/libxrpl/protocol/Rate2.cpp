#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/STAmount.h>

#include <cstdint>

namespace xrpl {

Rate const kParityRate(QUALITY_ONE);

namespace detail {

STAmount
asAmount(Rate const& rate)
{
    return {noIssue(), rate.value, -9, false};
}

}  // namespace detail

namespace nft {
Rate
transferFeeAsRate(std::uint16_t fee)
{
    return Rate{static_cast<std::uint32_t>(fee) * 10000};
}

}  // namespace nft

STAmount
multiply(STAmount const& amount, Rate const& rate)
{
    XRPL_ASSERT(rate.value, "xrpl::multiply : nonzero rate input");

    if (rate == kParityRate)
        return amount;

    return multiply(amount, detail::asAmount(rate), amount.asset());
}

STAmount
multiplyRound(STAmount const& amount, Rate const& rate, bool roundUp)
{
    XRPL_ASSERT(rate.value, "xrpl::multiplyRound : nonzero rate input");

    if (rate == kParityRate)
        return amount;

    return mulRound(amount, detail::asAmount(rate), amount.asset(), roundUp);
}

STAmount
multiplyRound(STAmount const& amount, Rate const& rate, Asset const& asset, bool roundUp)
{
    XRPL_ASSERT(rate.value, "xrpl::multiplyRound(Asset) : nonzero rate input");

    if (rate == kParityRate)
    {
        return amount;
    }

    return mulRound(amount, detail::asAmount(rate), asset, roundUp);
}

STAmount
divide(STAmount const& amount, Rate const& rate)
{
    XRPL_ASSERT(rate.value, "xrpl::divide : nonzero rate input");

    if (rate == kParityRate)
        return amount;

    return divide(amount, detail::asAmount(rate), amount.asset());
}

STAmount
divideRound(STAmount const& amount, Rate const& rate, bool roundUp)
{
    XRPL_ASSERT(rate.value, "xrpl::divideRound : nonzero rate input");

    if (rate == kParityRate)
        return amount;

    return divRound(amount, detail::asAmount(rate), amount.asset(), roundUp);
}

STAmount
divideRound(STAmount const& amount, Rate const& rate, Asset const& asset, bool roundUp)
{
    XRPL_ASSERT(rate.value, "xrpl::divideRound(Asset) : nonzero rate input");

    if (rate == kParityRate)
        return amount;

    return divRound(amount, detail::asAmount(rate), asset, roundUp);
}

}  // namespace xrpl
