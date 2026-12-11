#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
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
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

#include <gtest/gtest.h>
#include <helpers/Account.h>
#include <protocol/VaultTestHelpers.h>

#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_set>

namespace xrpl {
namespace {

// Rules with fixLendingProtocolV1_2 enabled or not, and nothing else. Rules keeps a
// reference to its preset set, so the sets are function statics.
Rules
makeRules(bool fixEnabled)
{
    static std::unordered_set<uint256, beast::Uhash<>> const kWithFix{fixLendingProtocolV1_2};
    static std::unordered_set<uint256, beast::Uhash<>> const kWithoutFix{};
    return Rules{fixEnabled ? kWithFix : kWithoutFix};
}

// Minimal bare LoanBroker SLE for helpers that only touch sfCoverAvailable
// and the broker's asset (e.g. creditToPosteriorBrokerCoverScale,
// getPosteriorBrokerCoverScale). Not a valid ledger entry on its own -- just
// enough for the helper's own field reads and type asserts.
std::shared_ptr<SLE>
makeBroker(Asset const& asset, Number const& coverAvailable)
{
    auto broker = std::make_shared<SLE>(keylet::loanBroker(uint256(2)));
    broker->at(sfCoverAvailable) = coverAvailable;
    associateAsset(*broker, asset);
    return broker;
}

TEST(LoanBrokerCover, broker_cover_scale_and_rounding)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    auto const vault = makeVault(iou, Number{0}, VaultVersion::FixedPrecision, 6);
    auto const broker = makeBroker(iou, Number{9'999'999'999'999'999, -6});
    STAmount const inflow{iou, Number{21, -6}};

    EXPECT_EQ(detail::getPosteriorBrokerCoverScale(vault, broker, inflow), -5);
    EXPECT_EQ(
        detail::roundToPosteriorBrokerCoverScale(
            vault, broker, inflow, Number::RoundingMode::TowardsZero),
        STAmount(iou, Number{20, -6}));

    broker->at(sfCoverAvailable) = Number{1'000'000'000'000'001, -5};
    associateAsset(*broker, iou);
    STAmount const outflow{iou, -Number{11, -6}};
    EXPECT_EQ(detail::getPosteriorBrokerCoverScale(vault, broker, outflow), -6);
    EXPECT_EQ(
        detail::roundToPosteriorBrokerCoverScale(
            vault, broker, outflow, Number::RoundingMode::TowardsZero),
        outflow);

    // CoverAvailable exactly 1e10 (exponent -5). Withdrawing 1e-6 re-fines
    // to -6; the posterior rounded amount is 1e-6, which isZeroAtScale(-5)
    // would treat as zero.
    broker->at(sfCoverAvailable) = Number{1, 10};
    associateAsset(*broker, iou);
    STAmount const refine{iou, -Number{1, -6}};
    EXPECT_EQ(detail::getPosteriorBrokerCoverScale(vault, broker, refine), -6);
    EXPECT_EQ(
        detail::roundToPosteriorBrokerCoverScale(
            vault, broker, refine, Number::RoundingMode::TowardsZero),
        refine);
}

// LoanSet refuses a DebtTotal the asset is not able to hold, and relies on the
// minimum cover of a DebtTotal that fits fitting too. Checked at the largest
// XRP and MPT amounts, where the cover is rounded up.
TEST(LoanBrokerCover, minimum_cover_fits_when_debt_total_fits)
{
    test::Account const issuer{"issuer"};
    struct Row
    {
        char const* name = nullptr;
        Asset asset;
        Number largest;
    };
    Row const rows[] = {
        {
            .name = "XRP",
            .asset = xrpIssue(),
            .largest = Number{static_cast<std::int64_t>(STAmount::kMaxNativeN)},
        },
        {
            .name = "MPT",
            .asset = MPTIssue{makeMptID(1, issuer.id())},
            .largest = Number{static_cast<std::int64_t>(kMaxMpTokenAmount)},
        },
    };

    for (auto const& row : rows)
    {
        for (VaultVersion const version : {VaultVersion::Legacy, VaultVersion::FixedPrecision})
        {
            auto const vault = makeVault(row.asset, row.largest, version, 0, row.largest);
            for (Number const& debtTotal : {row.largest, row.largest - 1, row.largest - 9})
            {
                for (std::uint32_t const rate : {100'000u, 99'999u, 50'001u, 1u})
                {
                    SCOPED_TRACE(row.name);
                    SCOPED_TRACE(rate);

                    Number const cover = minimumBrokerCover(debtTotal, TenthBips32{rate}, vault);

                    EXPECT_LE(cover, debtTotal);
                    EXPECT_TRUE(isRepresentable(row.asset, cover));
                }
            }
        }
    }
}

TEST(LoanBrokerCover, broker_cover_optional_inflow_boundaries)
{
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};

    auto const fixedIou = makeVault(iou, Number{0}, VaultVersion::FixedPrecision, 10);
    auto const iouBroker = makeBroker(iou, Number{9, 5});
    STAmount const iouUnit{iou, Number{1, -10}};
    EXPECT_EQ(
        checkOptionalBrokerCoverInflow(makeRules(true), fixedIou, iouBroker, STAmount{iou}),
        tesSUCCESS);
    EXPECT_EQ(
        checkOptionalBrokerCoverInflow(makeRules(true), fixedIou, iouBroker, iouUnit),
        tecLIMIT_EXCEEDED);

    auto const legacy = makeVault(iou, Number{0}, VaultVersion::CashBasis, 10);
    EXPECT_EQ(
        checkOptionalBrokerCoverInflow(makeRules(true), legacy, iouBroker, iouUnit), tesSUCCESS);

    for (Asset const asset : {Asset{xrpIssue()}, Asset{MPTIssue{makeMptID(1, issuer.id())}}})
    {
        auto const vault = makeVault(asset, Number{0}, VaultVersion::FixedPrecision, 0);
        auto const broker = makeBroker(asset, Number{9, 15});
        EXPECT_EQ(
            checkOptionalBrokerCoverInflow(
                makeRules(true), vault, broker, STAmount{asset, std::uint64_t{1}}),
            tecLIMIT_EXCEEDED);
    }
}

TEST(LoanBrokerCover, broker_cover_optional_inflow_scale_mismatch)
{
    // Base scale 6: CoverAvailable already carries 16 significant digits, so
    // any positive inflow needs a coarser posterior scale than the broker's
    // base scale. CoverAvailable (2e10) is also over the Open limit (9e9), so
    // both checks reject this input; the test checks that the scale-mismatch
    // check rejects it first. No input trips the scale check alone: anything
    // under 9e9 fits in 16 digits at the base scale.
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    auto const vault = makeVault(iou, Number{0}, VaultVersion::FixedPrecision, 6);
    auto const broker = makeBroker(iou, Number{2, 10});
    STAmount const amount{iou, Number{1, -5}};
    EXPECT_EQ(
        checkOptionalBrokerCoverInflow(makeRules(true), vault, broker, amount), tecLIMIT_EXCEEDED);
}

// A cover deposit is checked before the depositor's balance, so CoverAvailable
// plus the deposit can pass the largest amount an XRP or MPT asset is able to
// hold: 10^17 drops, or 2^63 - 1 units. cover + toLargest is that amount, and
// cover + pastLargest is above it.
struct CoverAboveAssetRangeRow
{
    char const* name = nullptr;
    Asset asset;
    Number cover;
    STAmount toLargest;
    STAmount pastLargest;
};

std::array<CoverAboveAssetRangeRow, 2>
makeCoverAboveAssetRangeRows(Asset const& mpt)
{
    Asset const xrp{xrpIssue()};
    return {
        CoverAboveAssetRangeRow{
            .name = "XRP",
            .asset = xrp,
            .cover = Number{10'000'000},
            .toLargest = STAmount{xrp, std::uint64_t{99'999'999'990'000'000ULL}},
            .pastLargest = STAmount{xrp, std::uint64_t{99'999'999'990'000'001ULL}},
        },
        CoverAboveAssetRangeRow{
            .name = "MPT",
            .asset = mpt,
            .cover = Number{2},
            .toLargest = STAmount{mpt, std::uint64_t{9'223'372'036'854'775'805ULL}},
            .pastLargest = STAmount{mpt, std::uint64_t{9'223'372'036'854'775'807ULL}},
        },
    };
}

// Post-fixLendingProtocolV1_2 a deposit that takes the cover past the asset's
// range is over the Open limit, the same as one that takes it to the largest
// amount.
TEST(LoanBrokerCover, broker_cover_optional_inflow_above_asset_range_rejected)
{
    test::Account const issuer{"issuer"};

    for (auto const& row : makeCoverAboveAssetRangeRows(MPTIssue{makeMptID(1, issuer.id())}))
    {
        SCOPED_TRACE(row.name);
        auto const vault = makeVault(row.asset, Number{0}, VaultVersion::FixedPrecision, 0);
        auto const broker = makeBroker(row.asset, row.cover);

        EXPECT_EQ(
            checkOptionalBrokerCoverInflow(makeRules(true), vault, broker, row.toLargest),
            tecLIMIT_EXCEEDED);
        EXPECT_EQ(
            checkOptionalBrokerCoverInflow(makeRules(true), vault, broker, row.pastLargest),
            tecLIMIT_EXCEEDED);

        // A Legacy or CashBasis Vault has no Open limit and does not build the sum.
        auto const cashBasis = makeVault(row.asset, Number{0}, VaultVersion::CashBasis, 0);
        EXPECT_EQ(
            checkOptionalBrokerCoverInflow(makeRules(true), cashBasis, broker, row.pastLargest),
            tesSUCCESS);
    }
}

// Pre-fixLendingProtocolV1_2 the same check throws, which a transactor reports as
// tefEXCEPTION. An XRP sum fails the range check and an MPT sum overflows the
// conversion to an integer.
TEST(LoanBrokerCover, broker_cover_optional_inflow_above_asset_range_throws_before_the_fix)
{
    test::Account const issuer{"issuer"};
    auto const rows = makeCoverAboveAssetRangeRows(MPTIssue{makeMptID(1, issuer.id())});
    CoverAboveAssetRangeRow const& xrpRow = rows[0];
    CoverAboveAssetRangeRow const& mptRow = rows[1];
    auto const xrpVault = makeVault(xrpRow.asset, Number{0}, VaultVersion::FixedPrecision, 0);
    auto const xrpBroker = makeBroker(xrpRow.asset, xrpRow.cover);
    auto const mptVault = makeVault(mptRow.asset, Number{0}, VaultVersion::FixedPrecision, 0);
    auto const mptBroker = makeBroker(mptRow.asset, mptRow.cover);

    EXPECT_EQ(
        checkOptionalBrokerCoverInflow(makeRules(false), xrpVault, xrpBroker, xrpRow.toLargest),
        tecLIMIT_EXCEEDED);
    EXPECT_EQ(
        checkOptionalBrokerCoverInflow(makeRules(false), mptVault, mptBroker, mptRow.toLargest),
        tecLIMIT_EXCEEDED);
    EXPECT_THROW(
        (void)checkOptionalBrokerCoverInflow(
            makeRules(false), xrpVault, xrpBroker, xrpRow.pastLargest),
        AmountOutOfRange);
    EXPECT_THROW(
        (void)checkOptionalBrokerCoverInflow(
            makeRules(false), mptVault, mptBroker, mptRow.pastLargest),
        std::overflow_error);
}

TEST(LoanBrokerCover, credit_to_posterior_broker_cover_scale_at_to_nearest_carry_cusp)
{
    // Base scale 6; CoverAvailable already has 16 significant digits, one
    // unit below the next power of ten. Number holds 19 digits, so the raw
    // sum CoverAvailable + raw is exact and never carries; the Downward
    // conversion to STAmount floors it at the unchanged base exponent. A
    // sub-unit raw amount (below the scale-6 grid) therefore credits
    // exactly zero.
    test::Account const issuer{"issuer"};
    Issue const iou{toCurrency("USD"), issuer.id()};
    Number const coverAvailable{9'999'999'999'999'999, -6};
    auto const vault =
        makeVault(iou, Number{0}, VaultVersion::FixedPrecision, 6, Number{0}, Number{0});
    auto const broker = makeBroker(iou, coverAvailable);

    STAmount const raw{iou, 5, -7};  // 0.0000005

    STAmount const credit =
        creditToPosteriorBrokerCoverScale(vault, broker, raw, Number::RoundingMode::Downward);

    // Sub-unit raw amount at the unchanged base exponent credits nothing.
    EXPECT_EQ(Number(credit), Number{0});

    // CA + credit must stay representable in 16 digits.
    Number const total = Number(coverAvailable) + Number(credit);
    EXPECT_EQ(Number(STAmount{iou, total}), total);
}

}  // namespace
}  // namespace xrpl
