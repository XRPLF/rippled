#include <xrpl/ledger/entries/AMMEntry.h>

#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/AMMHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AMMCore.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>

#include <expected>
#include <optional>
#include <tuple>
#include <utility>

namespace xrpl {

template <typename ViewT>
std::expected<std::tuple<STAmount, STAmount, STAmount>, TER>
AMMEntry<ViewT>::holds(
    std::optional<Asset> const& optAsset1,
    std::optional<Asset> const& optAsset2,
    FreezeHandling freezeHandling,
    AuthHandling authHandling) const
{
    auto const j = this->journal();
    auto const assets = [&] -> std::optional<std::pair<Asset, Asset>> {
        auto const asset1 = this->sleRef().at(sfAsset);
        auto const asset2 = this->sleRef().at(sfAsset2);
        if (optAsset1 && optAsset2)
        {
            if (invalidAMMAssetPair(
                    *optAsset1, *optAsset2, std::make_optional(std::make_pair(asset1, asset2))))
            {
                // This error can only be hit if the AMM is corrupted
                // LCOV_EXCL_START
                UNREACHABLE("xrpl::AMMEntry::holds : invalid optAsset1 or optAsset2");
                return std::nullopt;
                // LCOV_EXCL_STOP
            }
            return std::make_optional(std::make_pair(*optAsset1, *optAsset2));
        }
        auto const singleAsset =
            [&asset1, &asset2](Asset checkIssue) -> std::optional<std::pair<Asset, Asset>> {
            if (checkIssue == asset1)
            {
                return std::make_optional(std::make_pair(asset1, asset2));
            }
            if (checkIssue == asset2)
            {
                return std::make_optional(std::make_pair(asset2, asset1));
            }
            // Unreachable unless AMM corrupted.
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::AMMEntry::holds : invalid asset");
            return std::nullopt;
            // LCOV_EXCL_STOP
        };
        if (optAsset1)
        {
            return singleAsset(*optAsset1);
        }
        if (optAsset2)
        {
            // Cannot have Amount2 without Amount.
            UNREACHABLE("xrpl::AMMEntry::holds : optAsset2 without optAsset1");  // LCOV_EXCL_LINE
            return singleAsset(*optAsset2);                                      // LCOV_EXCL_LINE
        }
        return std::make_optional(std::make_pair(asset1, asset2));
    }();
    if (!assets)
        return std::unexpected(tecAMM_INVALID_TOKENS);
    auto const [amount1, amount2] = ammPoolHolds(
        this->readView(),
        this->sleRef().at(sfAccount),
        assets->first,
        assets->second,
        freezeHandling,
        authHandling,
        j);
    return std::make_tuple(amount1, amount2, this->sleRef().at(sfLPTokenBalance));
}

template class AMMEntry<ReadView>;
template class AMMEntry<ApplyView>;

}  // namespace xrpl
