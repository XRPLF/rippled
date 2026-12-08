#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/tx/transactors/lending/LoanManage.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <protocol/VaultTestHelpers.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <random>
#include <sstream>
#include <unordered_set>

namespace xrpl {
namespace {

// Rules keep a reference to their presets, so the presets must outlive them.
Rules const&
rulesWithFix()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets{fixLendingProtocolV1_2};
    static Rules const kRules{kPresets};
    return kRules;
}

Rules const&
rulesWithoutFix()
{
    static std::unordered_set<uint256, beast::Uhash<>> const kPresets;
    static Rules const kRules{kPresets};
    return kRules;
}

// Minimal bare LoanBroker SLE carrying the fields calculateDefaultCover reads:
// CoverAvailable, DebtTotal, and the two cover rates. Not a valid ledger entry
// on its own -- just enough for the function's own field reads.
std::shared_ptr<SLE>
makeBroker(
    Asset const& asset,
    Number const& coverAvailable,
    Number const& debtTotal,
    TenthBips32 coverRateMinimum,
    TenthBips32 coverRateLiquidation)
{
    auto broker = std::make_shared<SLE>(keylet::loanBroker(uint256(2)));
    broker->at(sfCoverAvailable) = coverAvailable;
    broker->at(sfDebtTotal) = debtTotal;
    broker->at(sfCoverRateMinimum) = coverRateMinimum.value();
    broker->at(sfCoverRateLiquidation) = coverRateLiquidation.value();
    associateAsset(*broker, asset);
    return broker;
}

// Minimal bare Loan SLE carrying the only field calculateDefaultCover reads:
// PrincipalOutstanding.
std::shared_ptr<SLE>
makeLoan(Asset const& asset, Number const& principalOutstanding)
{
    auto loan = std::make_shared<SLE>(keylet::loan(uint256(3)));
    loan->at(sfPrincipalOutstanding) = principalOutstanding;
    associateAsset(*loan, asset);
    return loan;
}

// Replicates calculateDefaultCover's uncapped XLS-66 raw cover computation
// (same Upward rounding), so tests can independently verify the
// CoverAvailable/PrincipalOutstanding cap without duplicating
// calculateDefaultCover itself.
Number
rawCoverFor(
    Number const& debtTotal,
    TenthBips32 coverRateMinimum,
    TenthBips32 coverRateLiquidation,
    Number const& principalOutstanding)
{
    NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
    Number const minimumCover = tenthBipsOfValue(debtTotal, coverRateMinimum);
    return std::min(tenthBipsOfValue(minimumCover, coverRateLiquidation), principalOutstanding);
}

// Replicates calculateDefaultCover's fallback when CoverAvailable cannot pay
// the rounded-up cover: the capped cover floored on AssetsAvailable's grid.
// It mirrors the implementation's Downward call, so it pins which branch ran
// (round-up or floor), not the floor value itself.
STAmount
flooredCoverFor(SLE::ConstRef vault, Number const& rawCover, Number const& coverAvailable)
{
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    return creditToPosteriorAvailableScale(
        vault, std::min(rawCover, coverAvailable), Number::RoundingMode::Downward);
}

struct CoverCase
{
    Number assetsAvailable;
    Number coverAvailable;
    Number debtTotal;
    TenthBips32 coverRateMinimum;
    TenthBips32 coverRateLiquidation;
    Number principalOutstanding;
};

// Builds the ledger entries for one case, calls calculateDefaultCover, and
// checks every invariant defaultLoanFixedPrecision itself asserts right after
// the call: cover is non-negative, never exceeds the broker's CoverAvailable,
// leaves AssetsAvailable + cover exactly representable (STAmount round-trips
// to the same Number) whenever the cover can carry AssetsAvailable's digits,
// and rounds CoverAvailable - cover by at most half an ulp.
void
checkCoverCase(Asset const& asset, std::uint8_t scale, CoverCase const& in)
{
    auto const vault = makeVault(
        asset,
        in.assetsAvailable,
        VaultVersion::FixedPrecision,
        scale,
        Number{0},
        in.assetsAvailable);
    auto const broker = makeBroker(
        asset, in.coverAvailable, in.debtTotal, in.coverRateMinimum, in.coverRateLiquidation);
    auto const loan = makeLoan(asset, in.principalOutstanding);

    STAmount const cover = LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix());

    Number const rawCover = rawCoverFor(
        in.debtTotal, in.coverRateMinimum, in.coverRateLiquidation, in.principalOutstanding);

    std::ostringstream context;
    context << "scale=" << int(scale) << " assetsAvailable=" << in.assetsAvailable
            << " coverAvailable=" << in.coverAvailable << " debtTotal=" << in.debtTotal
            << " coverRateMinimum=" << in.coverRateMinimum.value()
            << " coverRateLiquidation=" << in.coverRateLiquidation.value()
            << " principalOutstanding=" << in.principalOutstanding << " rawCover=" << rawCover
            << " cover=" << Number(cover);

    EXPECT_GE(Number(cover), Number{0}) << "cover < 0: " << context.str();
    EXPECT_LE(Number(cover), in.coverAvailable)
        << "cover exceeds CoverAvailable: " << context.str();

    // AssetsAvailable + cover is exact unless AssetsAvailable has digits finer
    // than the 16-digit cover can carry; then no cover cancels them, and the
    // sum rounds by at most half an ulp of its posterior grid.
    Number const vaultSum = in.assetsAvailable + Number(cover);
    STAmount const vaultRounded{asset, vaultSum};
    bool const coverCanCarryAssetsAvailable =
        roundToAsset(
            asset,
            in.assetsAvailable,
            xrpl::scale(Number(cover), asset),
            Number::RoundingMode::TowardsZero) == in.assetsAvailable;
    if (coverCanCarryAssetsAvailable)
    {
        EXPECT_EQ(Number(vaultRounded), vaultSum)
            << "AssetsAvailable + cover not exactly 16-digit representable: " << context.str();
    }
    else
    {
        Number const vaultRoundingError = abs(Number(vaultRounded) - vaultSum);
        EXPECT_LE(vaultRoundingError, Number(5, xrpl::scale(Number(vaultRounded), asset) - 1))
            << "AssetsAvailable + cover rounding error exceeds half a posterior ulp: "
            << context.str();
    }

    // The LoanBroker absorbs the rounding: CoverAvailable - cover rounds to
    // nearest, so the error stays within half an ulp of its posterior grid.
    Number const brokerSum = in.coverAvailable - Number(cover);
    STAmount const brokerRounded{asset, brokerSum};
    Number const brokerRoundingError = abs(Number(brokerRounded) - brokerSum);
    EXPECT_LE(brokerRoundingError, Number(5, xrpl::scale(Number(brokerRounded), asset) - 1))
        << "CoverAvailable - cover rounding error exceeds half a posterior ulp: " << context.str();
}

// The cover is rounded up on AssetsAvailable's grid when CoverAvailable can
// pay for it, and floored otherwise. Checks the result against both rules and the bounds of each.
void
checkRoundUpCase(Asset const& asset, std::uint8_t scale, CoverCase const& in)
{
    auto const vault = makeVault(
        asset,
        in.assetsAvailable,
        VaultVersion::FixedPrecision,
        scale,
        Number{0},
        in.assetsAvailable);
    auto const broker = makeBroker(
        asset, in.coverAvailable, in.debtTotal, in.coverRateMinimum, in.coverRateLiquidation);
    auto const loan = makeLoan(asset, in.principalOutstanding);

    STAmount const cover = LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix());
    Number const rawCover = rawCoverFor(
        in.debtTotal, in.coverRateMinimum, in.coverRateLiquidation, in.principalOutstanding);
    STAmount const floored = flooredCoverFor(vault, rawCover, *broker->at(sfCoverAvailable));

    std::ostringstream context;
    context << "scale=" << int(scale) << " assetsAvailable=" << in.assetsAvailable
            << " coverAvailable=" << in.coverAvailable << " debtTotal=" << in.debtTotal
            << " coverRateMinimum=" << in.coverRateMinimum.value()
            << " coverRateLiquidation=" << in.coverRateLiquidation.value()
            << " principalOutstanding=" << in.principalOutstanding << " rawCover=" << rawCover
            << " floored=" << Number(floored) << " cover=" << Number(cover);

    EXPECT_LE(Number(cover), in.coverAvailable)
        << "cover exceeds CoverAvailable: " << context.str();
    EXPECT_GE(Number(cover), Number(floored)) << "cover below the floor: " << context.str();
    if (asset.integral())
    {
        // One unit is the asset's own: the cover is the formula cover rounded up when
        // CoverAvailable can pay it, and the capped cover rounded down otherwise.
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        STAmount const ceiled{asset, rawCover};
        EXPECT_EQ(cover, Number(ceiled) <= in.coverAvailable ? ceiled : floored)
            << "integral cover not on the asset's unit: " << context.str();
        return;
    }

    // The grid point is AssetsAvailable + the formula cover rounded up at the grid of that sum,
    // which is never finer than the vault's base grid. One unit is that grid's step.
    Number gridPoint{0};
    int unitScale = 0;
    {
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        Number const sum = in.assetsAvailable + rawCover;
        unitScale = detail::liveScale(sum, asset, -static_cast<int>(scale));
        gridPoint = roundToAsset(asset, sum, unitScale, Number::RoundingMode::Upward);
    }
    Number const unit{1, unitScale};

    if (cover == floored)
    {
        // No round-up happened: the formula cover cannot be below the floor's, or CoverAvailable
        // is too small for the grid point (one more unit of slack: the credit is rounded to 16
        // digits).
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        EXPECT_TRUE(
            rawCover > in.coverAvailable || Number(cover) >= rawCover ||
            (gridPoint - in.assetsAvailable) + unit > in.coverAvailable)
            << "no round-up although CoverAvailable could pay it: " << context.str();
        return;
    }

    // AssetsAvailable + cover is on the grid point or less than one unit above it. The cover is
    // at least raw, and less than raw + one unit, or two when AssetsAvailable has digits finer
    // than the grid and the cover cannot carry them.
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    Number const posterior = in.assetsAvailable + Number(cover);
    EXPECT_GE(posterior, gridPoint) << "below the grid point: " << context.str();
    EXPECT_LT(posterior, gridPoint + unit)
        << "a unit or more above the grid point: " << context.str();
    EXPECT_GE(Number(cover), rawCover) << "cover below the formula cover: " << context.str();
    bool const availableOnGrid =
        roundToAsset(asset, in.assetsAvailable, unitScale, Number::RoundingMode::TowardsZero) ==
        in.assetsAvailable;
    EXPECT_LT(Number(cover) - rawCover, availableOnGrid ? unit : unit * 2)
        << "cover too far above raw: " << context.str();
}

}  // namespace

TEST(LoanDefaultCover, hand_picked_cases)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    std::uint8_t const scale = 6;

    TenthBips32 const halfRate = percentageToTenthBips(50);
    TenthBips32 const fullRate = lending::kMaxCoverRate;

    // checkCoverCase checks the ledger invariants; checkRoundUpCase bounds the cover from above
    // (less than one or two grid units over the formula cover).
    auto const check = [&](CoverCase const& in) {
        checkCoverCase(iou, scale, in);
        checkRoundUpCase(iou, scale, in);
    };

    // Open zone: AssetsAvailable and CoverAvailable both well under the Open
    // limit (9 * 10^9 at Scale 6); every grid involved stays at the fine
    // (scale-6) exponent.
    check({
        .assetsAvailable = Number{1000},
        .coverAvailable = Number{5000},
        .debtTotal = Number{10000},
        .coverRateMinimum = halfRate,
        .coverRateLiquidation = halfRate,
        .principalOutstanding = Number{2000},
    });

    // CoverAvailable coarsened above the Open limit (20,000,000,000.00000,
    // 16 significant digits); AssetsAvailable stays small and fine.
    Number const coarseCoverAvailable{2'000'000'000'000'000, -5};
    check({
        .assetsAvailable = Number{100},
        .coverAvailable = coarseCoverAvailable,
        .debtTotal = Number{1000},
        .coverRateMinimum = fullRate,
        .coverRateLiquidation = fullRate,
        .principalOutstanding = Number{500},
    });

    // AssetsAvailable one unit below a power of ten (9,999,999,999.999999,
    // 16 significant digits already); CoverAvailable stays small and fine.
    Number const coarseAssetsAvailable{9'999'999'999'999'999, -6};
    check({
        .assetsAvailable = coarseAssetsAvailable,
        .coverAvailable = Number{50},
        .debtTotal = Number{1000},
        .coverRateMinimum = fullRate,
        .coverRateLiquidation = fullRate,
        .principalOutstanding = Number{30},
    });

    // Both AssetsAvailable and CoverAvailable coarsened.
    check({
        .assetsAvailable = coarseAssetsAvailable,
        .coverAvailable = coarseCoverAvailable,
        .debtTotal = Number{1000},
        .coverRateMinimum = fullRate,
        .coverRateLiquidation = fullRate,
        .principalOutstanding = Number{900},
    });

    // Cover capped by CoverAvailable: the uncapped XLS-66 amount vastly
    // exceeds the broker's available cover.
    check({
        .assetsAvailable = Number{1000},
        .coverAvailable = Number{1},
        .debtTotal = Number{1'000'000},
        .coverRateMinimum = fullRate,
        .coverRateLiquidation = fullRate,
        .principalOutstanding = Number{1'000'000},
    });

    // Cover capped by PrincipalOutstanding: DebtTotal times both rates would
    // exceed the Loan's own outstanding principal.
    check({
        .assetsAvailable = Number{1000},
        .coverAvailable = Number{1'000'000},
        .debtTotal = Number{1'000'000},
        .coverRateMinimum = fullRate,
        .coverRateLiquidation = fullRate,
        .principalOutstanding = Number{5},
    });
}

// Rounding up on the vault's grid: the cases where the floor loses most or all of the cover, and
// the cases where CoverAvailable cannot pay the rounded-up amount.
TEST(LoanDefaultCover, rounds_up_when_coverage_allows)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    std::uint8_t const scale = 1;
    TenthBips32 const fullRate = lending::kMaxCoverRate;

    auto const cover = [&](CoverCase const& in) {
        checkRoundUpCase(iou, scale, in);
        auto const vault = makeVault(
            iou,
            in.assetsAvailable,
            VaultVersion::FixedPrecision,
            scale,
            Number{0},
            in.assetsAvailable);
        auto const broker = makeBroker(
            iou, in.coverAvailable, in.debtTotal, in.coverRateMinimum, in.coverRateLiquidation);
        auto const loan = makeLoan(iou, in.principalOutstanding);
        return Number(LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix()));
    };

    // AssetsAvailable + 1 crosses 10^15, where the grid becomes 1. The floor pays 0.1.
    EXPECT_EQ(
        cover({
            .assetsAvailable = Number{9'999'999'999'999'999LL, -1},
            .coverAvailable = Number{5},
            .debtTotal = Number{1},
            .coverRateMinimum = fullRate,
            .coverRateLiquidation = fullRate,
            .principalOutstanding = Number{1},
        }),
        Number(11, -1));

    // A cover of 0.5 is below one unit of the grid of 1. The floor pays nothing.
    EXPECT_EQ(
        cover({
            .assetsAvailable = Number{1'000'000'000'000'000LL},
            .coverAvailable = Number{5},
            .debtTotal = Number{1},
            .coverRateMinimum = fullRate,
            .coverRateLiquidation = fullRate,
            .principalOutstanding = Number(5, -1),
        }),
        Number{1});

    // CoverAvailable equals the cover, so it cannot pay the rounded-up amount: the floor applies.
    EXPECT_EQ(
        cover({
            .assetsAvailable = Number{9'999'999'999'999'999LL, -1},
            .coverAvailable = Number{1},
            .debtTotal = Number{1},
            .coverRateMinimum = fullRate,
            .coverRateLiquidation = fullRate,
            .principalOutstanding = Number{1},
        }),
        Number(1, -1));

    // The cover is below one unit of the grid of 1 and CoverAvailable is below that unit: nothing
    // is credited, and the credit is not negative.
    EXPECT_EQ(
        cover({
            .assetsAvailable = Number{1'000'000'000'000'000LL},
            .coverAvailable = Number(1, -1),
            .debtTotal = Number{1},
            .coverRateMinimum = TenthBips32{9'999},
            .coverRateLiquidation = fullRate,
            .principalOutstanding = Number{1},
        }),
        Number{0});

    // The cover is on the grid already: nothing is added.
    EXPECT_EQ(
        cover({
            .assetsAvailable = Number{1'000'000'000'000'000LL},
            .coverAvailable = Number{5},
            .debtTotal = Number{3},
            .coverRateMinimum = fullRate,
            .coverRateLiquidation = fullRate,
            .principalOutstanding = Number{3},
        }),
        Number{3});

    // The cover is 1e-20, far below the grid of 10. The rounded-up credit is one whole unit.
    Number const available{9'999'999'999'999'999LL, 1};
    EXPECT_EQ(
        cover({
            .assetsAvailable = available,
            .coverAvailable = Number{100},
            .debtTotal = Number(1, -10),
            .coverRateMinimum = TenthBips32{1},
            .coverRateLiquidation = TenthBips32{1},
            .principalOutstanding = Number(1, -10),
        }),
        Number(1, 1));
}

// AssetsAvailable has a digit (1e-9) finer than the grid of AssetsAvailable + cover (1e-8). The
// formula cover is the principal 94742309.503 (the cap), covered by CoverAvailable.
//
// AA + raw = 94742339.926011475 has 17 digits, so the grid is 1e-8 and the grid point S
// is 94742339.92601148 (rounded up). The credit S - AA = 94742309.503000005 needs 17 digits and
// rounds up to 94742309.50300001, which is raw + 1e-8. AA + credit = 94742339.926011485 is a tie
// between ...148 (S) and ...149; the ledger rounds to nearest even, which is S.
//
// With AA = 30.423011476 the sum is 94742339.926011476, S is again ...148, and the credit is
// again raw + 1e-8. AA + credit = 94742339.926011486 rounds to ...149, which is S + 1e-8.
TEST(LoanDefaultCover, rounds_up_when_available_has_digits_finer_than_the_grid)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    std::uint8_t const scale = 9;
    Number const principal{94'742'309'503LL, -3};
    TenthBips32 const tenPercent = percentageToTenthBips(10);

    auto const run = [&](Number const& available, Number const& expectedAfter) {
        CoverCase const in{
            .assetsAvailable = available,
            .coverAvailable = Number{1, 8},
            .debtTotal = Number{1, 9},
            .coverRateMinimum = tenPercent,
            .coverRateLiquidation = lending::kMaxCoverRate,
            .principalOutstanding = principal,
        };
        checkRoundUpCase(iou, scale, in);
        auto const vault =
            makeVault(iou, available, VaultVersion::FixedPrecision, scale, Number{0}, available);
        auto const broker = makeBroker(
            iou, in.coverAvailable, in.debtTotal, in.coverRateMinimum, in.coverRateLiquidation);
        auto const loan = makeLoan(iou, principal);
        STAmount const cover =
            LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix());
        EXPECT_EQ(Number(cover), principal + Number(1, -8));
        EXPECT_EQ(Number(STAmount{iou, available + Number(cover)}), expectedAfter);
    };
    Number const gridPoint{9'474'233'992'601'148LL, -8};
    run(Number{30'423'011'475LL, -9}, gridPoint);
    run(Number{30'423'011'476LL, -9}, gridPoint + Number(1, -8));
}

// The raw cover carries more than 16 digits and is large enough that its last
// 16-digit place is coarser than AssetsAvailable's grid. The sum must be rounded
// up, or floored when CoverAvailable cannot pay the round-up, from the exact raw
// cover: truncating the cover to 16 digits first could cost the Vault one
// posterior unit.
TEST(LoanDefaultCover, uses_exact_raw_cover)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    std::uint8_t const scale = 6;

    Number const assetsAvailable{5, -6};
    Number const coverAvailable{2, 11};
    Number const debtTotal{1'234'567'890'123'457LL, -4};
    TenthBips32 const rate = percentageToTenthBips(33);
    Number const principalOutstanding{2, 11};

    auto const vault = makeVault(
        iou, assetsAvailable, VaultVersion::FixedPrecision, scale, Number{0}, assetsAvailable);
    auto const broker = makeBroker(iou, coverAvailable, debtTotal, rate, rate);
    auto const loan = makeLoan(iou, principalOutstanding);

    Number const rawCover = rawCoverFor(debtTotal, rate, rate, principalOutstanding);
    // The case only means something if truncating the raw cover to 16 digits
    // loses digits that its sum with AssetsAvailable would keep.
    ASSERT_NE(Number(STAmount{iou, rawCover}), rawCover);

    STAmount const cover = LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix());

    // Round the exact sum up, then take the 16-digit credit, also rounded up.
    STAmount const expected = [&] {
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        Number const sum = assetsAvailable + rawCover;
        Number const ceiledSum =
            roundToAsset(iou, sum, xrpl::scale(sum, iou), Number::RoundingMode::Upward);
        return STAmount{iou, ceiledSum - assetsAvailable};
    }();
    EXPECT_EQ(cover, expected) << "rawCover=" << rawCover << " cover=" << Number(cover);

    // CoverAvailable covers the raw cover but sits just below the rounded-up amount, so the floor
    // fallback runs on the exact raw cover: floor the exact sum, then take the 16-digit credit,
    // also rounded down.
    Number const shortCoverAvailable = [&] {
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        return Number(STAmount{iou, rawCover});
    }();
    ASSERT_GE(shortCoverAvailable, rawCover);
    ASSERT_LT(shortCoverAvailable, Number(expected));
    auto const shortBroker = makeBroker(iou, shortCoverAvailable, debtTotal, rate, rate);
    STAmount const flooredCover =
        LoanManage::calculateDefaultCover(loan, shortBroker, vault, rulesWithFix());

    STAmount const expectedFloor = [&] {
        NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
        Number const sum = assetsAvailable + rawCover;
        Number const flooredSum =
            roundToAsset(iou, sum, xrpl::scale(sum, iou), Number::RoundingMode::Downward);
        return STAmount{iou, flooredSum - assetsAvailable};
    }();
    // Flooring the 16-digit truncated raw cover instead would give a different credit.
    STAmount const truncatedFloor = [&] {
        NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
        Number const sum = assetsAvailable + Number(STAmount{iou, rawCover});
        Number const flooredSum =
            roundToAsset(iou, sum, xrpl::scale(sum, iou), Number::RoundingMode::Downward);
        return STAmount{iou, flooredSum - assetsAvailable};
    }();
    EXPECT_NE(expectedFloor, truncatedFloor);
    EXPECT_EQ(flooredCover, expectedFloor)
        << "rawCover=" << rawCover << " cover=" << Number(flooredCover);
}

TEST(LoanDefaultCover, integral_asset_cases)
{
    test::Account const issuer{"issuer"};
    TenthBips32 const fullRate = lending::kMaxCoverRate;

    for (Asset const asset : {Asset{xrpIssue()}, Asset{MPTIssue{makeMptID(1, issuer.id())}}})
    {
        // Integral assets have no fractional grid (Scale is unused), so the
        // same cover arithmetic must still land exactly for whole-unit
        // amounts.
        checkCoverCase(
            asset,
            0,
            {
                .assetsAvailable = Number{1000},
                .coverAvailable = Number{200},
                .debtTotal = Number{900},
                .coverRateMinimum = fullRate,
                .coverRateLiquidation = fullRate,
                .principalOutstanding = Number{150},
            });
        checkRoundUpCase(
            asset,
            0,
            {
                .assetsAvailable = Number{1000},
                .coverAvailable = Number{200},
                .debtTotal = Number{900},
                .coverRateMinimum = fullRate,
                .coverRateLiquidation = fullRate,
                .principalOutstanding = Number{150},
            });

        // With 1% minimum and 50% liquidation, the formula cover is DebtTotal / 200. It rounds up
        // to a whole unit when CoverAvailable can pay that, and is floored otherwise.
        auto const coverFor = [&](Number const& debtTotal, Number const& coverAvailable) {
            CoverCase const in{
                .assetsAvailable = Number{1000},
                .coverAvailable = coverAvailable,
                .debtTotal = debtTotal,
                .coverRateMinimum = percentageToTenthBips(1),
                .coverRateLiquidation = percentageToTenthBips(50),
                .principalOutstanding = Number{100},
            };
            checkCoverCase(asset, 0, in);
            checkRoundUpCase(asset, 0, in);
            auto const vault = makeVault(
                asset,
                in.assetsAvailable,
                VaultVersion::FixedPrecision,
                0,
                Number{0},
                in.assetsAvailable);
            auto const broker = makeBroker(
                asset,
                in.coverAvailable,
                in.debtTotal,
                in.coverRateMinimum,
                in.coverRateLiquidation);
            auto const loan = makeLoan(asset, in.principalOutstanding);
            return Number(LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix()));
        };
        // A formula cover of 0.5 (DebtTotal of 100) is below one whole unit and rounds up to one.
        EXPECT_EQ(coverFor(Number{100}, Number{1}), Number{1});
        // CoverAvailable is below the rounded-up unit: the capped cover is floored to nothing.
        EXPECT_EQ(coverFor(Number{100}, Number{0}), Number{0});
        // A formula cover of 1.5 (DebtTotal of 300) rounds up to 2, which CoverAvailable of 1
        // cannot pay: the cover is capped at CoverAvailable and floored to 1.
        EXPECT_EQ(coverFor(Number{300}, Number{1}), Number{1});
    }
}

// Without fixLendingProtocolV1_2 the cover is never rounded up: an IOU cover is floored on
// AssetsAvailable's grid even when CoverAvailable could pay the round-up, and an integral cover is
// truncated to whole units.
TEST(LoanDefaultCover, not_rounded_up_without_fix)
{
    TenthBips32 const tenPercent = percentageToTenthBips(10);
    TenthBips32 const halfLiquidation = percentageToTenthBips(50);

    // IOU at scale 0: a raw cover of 0.5 on AssetsAvailable 1000 rounds up to 1 with the fix
    // and floors to 0 without it.
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    auto const iouVault =
        makeVault(iou, Number{1'000}, VaultVersion::FixedPrecision, 0, Number{0}, Number{1'000});
    auto const iouBroker = makeBroker(iou, Number{100}, Number{10}, tenPercent, halfLiquidation);
    auto const iouLoan = makeLoan(iou, Number{10});
    EXPECT_EQ(
        Number(LoanManage::calculateDefaultCover(iouLoan, iouBroker, iouVault, rulesWithFix())),
        Number{1});
    EXPECT_EQ(
        Number(LoanManage::calculateDefaultCover(iouLoan, iouBroker, iouVault, rulesWithoutFix())),
        Number{0});

    // XRP and MPT: the same raw cover of 0.5 rounds up to one unit with the fix and truncates to
    // nothing without it.
    for (Asset const asset : {Asset{xrpIssue()}, Asset{MPTIssue{makeMptID(1, issuer.id())}}})
    {
        auto const vault = makeVault(
            asset, Number{1'000}, VaultVersion::FixedPrecision, 0, Number{0}, Number{1'000});
        auto const broker = makeBroker(asset, Number{100}, Number{10}, tenPercent, halfLiquidation);
        auto const loan = makeLoan(asset, Number{10});
        EXPECT_EQ(
            Number(LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithFix())),
            Number{1});
        EXPECT_EQ(
            Number(LoanManage::calculateDefaultCover(loan, broker, vault, rulesWithoutFix())),
            Number{0});

        // A raw cover of 1.5 (DebtTotal of 30) truncates to 1 without the fix, where rounding to
        // nearest or up would give 2.
        auto const wholeUnitBroker =
            makeBroker(asset, Number{100}, Number{30}, tenPercent, halfLiquidation);
        EXPECT_EQ(
            Number(LoanManage::calculateDefaultCover(loan, wholeUnitBroker, vault, rulesWithFix())),
            Number{2});
        EXPECT_EQ(
            Number(
                LoanManage::calculateDefaultCover(loan, wholeUnitBroker, vault, rulesWithoutFix())),
            Number{1});
    }
}

TEST(LoanDefaultCover, randomized_sweep)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};

    // NOLINTNEXTLINE(bugprone-random-generator-seed): fixed seed for reproducible test
    std::mt19937 rng{20261002u};
    constexpr int kIterations = 5000;

    auto const pickScale = [&rng] -> std::uint8_t {
        std::uniform_int_distribution<int> dist(0, kFixedPrecisionVaultMaximumIouScale);
        return static_cast<std::uint8_t>(dist(rng));
    };
    auto const pickRate = [&rng] -> TenthBips32 {
        std::uniform_int_distribution<std::uint32_t> dist(0, lending::kMaxCoverRate.value());
        return TenthBips32{dist(rng)};
    };
    // Mantissa with 1 to 16 digits, biased toward landing exactly on a power
    // of ten or one unit below it (all nines) -- the cusps where coarsening
    // and carries are most likely to surface a bug. Always positive, since
    // these stand in for ledger balances.
    auto const pickMantissa = [&rng] -> std::int64_t {
        std::uniform_int_distribution<int> digitsDist(1, 16);
        int const digits = digitsDist(rng);
        std::int64_t powerOfTen = 1;
        for (int i = 0; i < digits - 1; ++i)
            powerOfTen *= 10;

        std::uniform_int_distribution<int> shapeDist(0, 9);
        int const shape = shapeDist(rng);
        if (shape == 0)
            return powerOfTen;  // bare power of ten
        if (shape == 1)
            return (powerOfTen * 10) - 1;  // all nines, one digit up

        std::uniform_int_distribution<std::int64_t> mantissaDist(powerOfTen, (powerOfTen * 10) - 1);
        return mantissaDist(rng);
    };
    // A FixedPrecision Vault never holds a balance finer than its own Scale
    // (exponent must be >= -scale); minExponent enforces that so every
    // generated case is a state the real system could actually reach.
    auto const pickExponent = [&rng](int minExponent) -> int {
        std::uniform_int_distribution<int> dist(minExponent, minExponent + 25);
        return dist(rng);
    };
    auto const pickNumber = [&](int minExponent) -> Number {
        return Number{pickMantissa(), pickExponent(minExponent)};
    };

    for (int i = 0; i < kIterations; ++i)
    {
        std::uint8_t const scale = pickScale();
        int const minExponent = -static_cast<int>(scale);
        CoverCase const in{
            .assetsAvailable = pickNumber(minExponent),
            .coverAvailable = pickNumber(minExponent),
            .debtTotal = pickNumber(minExponent),
            .coverRateMinimum = pickRate(),
            .coverRateLiquidation = pickRate(),
            .principalOutstanding = pickNumber(minExponent),
        };

        checkCoverCase(iou, scale, in);
        checkRoundUpCase(iou, scale, in);
    }
}

}  // namespace xrpl
