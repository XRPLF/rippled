#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
// Needed for standalone compilation of sfScale/sfLEVersion assignment below;
// full-TU builds already see it transitively, so misc-include-cleaner flags
// it as unused there. Keep it so this header still compiles on its own.
#include <xrpl/protocol/STInteger.h>  // NOLINT(misc-include-cleaner)
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTakesAsset.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>

namespace xrpl {

// Rules with fixLendingProtocolV1_2 enabled and nothing else, for the vault helpers
// that take Rules only to read that amendment. Rules keeps a reference to its
// preset set, so both are function statics.
inline Rules const&
getLendingFixRules()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets{fixLendingProtocolV1_2};
    static Rules const kRules{kPresets};
    return kRules;
}

// Rules with no amendment enabled, for the behaviour before fixLendingProtocolV1_2.
inline Rules const&
getPreLendingFixRules()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets{};
    static Rules const kRules{kPresets};
    return kRules;
}

// Shared by VaultGridTests, VaultBalanceTests and LoanBrokerCoverTests. For
// FixedPrecision, getAssetsTotal derives from AssetsAvailable plus
// AssetsDeployed rather than reading the stored AssetsTotal cache, so a
// FixedPrecision vault must have AssetsAvailable (and, if requested, a
// non-zero AssetsDeployed) seeded separately from assetsTotal. By default
// AssetsAvailable is assetsTotal - assetsDeployed, so the derived total
// equals assetsTotal; pass assetsAvailable explicitly to decouple it (e.g.
// to leave assetsTotal as a deliberately stale cache). Legacy/CashBasis
// vaults have no AssetsDeployed field and normally leave AssetsAvailable
// unset, but some cash-flow tests need it seeded too, so assetsAvailable is
// honored for those versions as well when given.
inline std::shared_ptr<SLE>
makeVault(
    Asset const& asset,
    Number const& assetsTotal,
    std::optional<VaultVersion> version,
    std::uint8_t scaleValue = kVaultDefaultIouScale,
    Number const& assetsDeployed = Number{0},
    std::optional<Number> assetsAvailable = std::nullopt)
{
    auto vault = std::make_shared<SLE>(keylet::vault(uint256(1)));
    vault->setFieldIssue(sfAsset, STIssue{sfAsset, asset});
    vault->at(sfAssetsTotal) = assetsTotal;
    if (!asset.integral())
        vault->at(sfScale) = scaleValue;
    if (version)
        vault->at(sfLEVersion) = std::to_underlying(*version);
    if (version == VaultVersion::FixedPrecision)
    {
        vault->at(sfAssetsAvailable) = assetsAvailable.value_or(assetsTotal - assetsDeployed);
        vault->at(sfAssetsDeployed) = assetsDeployed;
    }
    else if (assetsAvailable)
    {
        vault->at(sfAssetsAvailable) = *assetsAvailable;
    }
    associateAsset(*vault, asset);
    return vault;
}

// A Vault whose AssetsAvailable and lent out amount each fit the asset, and an
// inflow that takes their sum above the largest amount the asset is able to
// hold. A FixedPrecision Vault keeps the lent out amount in AssetsDeployed. A
// Legacy or CashBasis Vault only counts it in its stored AssetsTotal.
struct AboveAssetRangeRow
{
    char const* name = nullptr;
    Asset asset;
    Number assetsAvailable;
    Number assetsDeployed;
    Number inflow;
};

// The largest XRP amount is 10^17 drops and the largest MPT amount is
// 2^63 - 1, about 9.2234 * 10^18. Each row lends out 4.5 * 10^15, which is
// below the Open limit of 9 * 10^15. The XRP row comes first.
inline std::array<AboveAssetRangeRow, 2>
makeAboveAssetRangeRows(Asset const& mpt)
{
    return {
        AboveAssetRangeRow{
            // 9.5 * 10^16 + 4.5 * 10^15 + 10^15 = 1.005 * 10^17.
            .name = "XRP",
            .asset = xrpIssue(),
            .assetsAvailable = Number{95'000'000'000'000'000LL},
            .assetsDeployed = Number{4'500'000'000'000'000LL},
            .inflow = Number{1'000'000'000'000'000LL},
        },
        AboveAssetRangeRow{
            // 9.21 * 10^18 + 4.5 * 10^15 + 10^16 = 9.2245 * 10^18.
            .name = "MPT",
            .asset = mpt,
            .assetsAvailable = Number{9'210'000'000'000'000'000LL},
            .assetsDeployed = Number{4'500'000'000'000'000LL},
            .inflow = Number{10'000'000'000'000'000LL},
        },
    };
}

}  // namespace xrpl
