#include <test/jtx/Account.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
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
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>

namespace xrpl {

// True unit tests of the vault helpers. The functions under test read only
// fields from the vault SLEs and, for the share conversions, a Rules object,
// never a ledger view, so bare in-memory SLEs are enough; there is no
// jtx::Env and no transaction submitted anywhere in this file.
//
// Number regime: this suite relies on the default thread_local Number
// mantissa range, which src/libxrpl/basics/Number.cpp initializes to
// Large330 (19-digit mantissa, post-fixCleanup3_3_0 cusp-rounding behavior):
//
//   thread_local std::reference_wrapper<MantissaRange const> Number::kRange =
//       MantissaRange::Access::mantissaRange(MantissaRange::MantissaScale::Large330);
//
// Unlike transaction processing, this test never installs a Rules object
// as the current rules, so STAmount::operator=(Number const&) always takes its
// !getCurrentTransactionRules() branch and calls fromNumber, independent
// of amendment state. testProbeLarge330Regime() below asserts directly on a
// value that only round-trips exactly under Large330, pinning the regime
// rather than merely asserting it by comment.
class VaultHelpers_test : public beast::unit_test::Suite
{
private:
    // A single row of the clampToAssetsTotalScale table. assetsTotal and
    // delta must already be genuine, on-grid STAmount values for asset.
    struct Case
    {
        char const* name = nullptr;
        Number assetsTotal;
        Number delta;
        std::optional<Number> expected;  // nullopt means tecPRECISION_LOSS
    };

    // Builds a bare ltVAULT SLE. With fixedScale absent, sfLEVersion stays
    // absent too, preserving the Legacy behavior exercised by the
    // existing clamp table. With fixedScale set, the SLE is stamped
    // FixedPrecision with that Scale, exercising clampToAssetsTotalScale's
    // roundToPosteriorVaultScale branch instead.
    static std::shared_ptr<SLE>
    makeVault(
        Asset const& asset,
        Number const& assetsTotal,
        std::optional<std::uint8_t> fixedScale = std::nullopt)
    {
        auto vault = std::make_shared<SLE>(keylet::vault(UInt256(1)));
        vault->setFieldIssue(sfAsset, STIssue{sfAsset, asset});
        vault->at(sfAssetsTotal) = assetsTotal;
        associateAsset(*vault, asset);
        if (fixedScale)
        {
            vault->at(sfLEVersion) = std::to_underlying(VaultVersion::FixedPrecision);
            vault->at(sfScale) = *fixedScale;
            // FixedPrecision derives its total from these two fields.
            vault->at(sfAssetsAvailable) = assetsTotal;
            vault->at(sfAssetsDeployed) = Number{0};
        }
        return vault;
    }

    // Runs every case in cases against asset, once per ambient rounding
    // mode. The function must give the same answer under all four modes,
    // and its answer must match the hand-derived expected value.
    // fixedScale, when set, builds a FixedPrecision vault at that Scale
    // instead of the default Legacy vault.
    template <std::size_t N>
    void
    runCases(
        Asset const& asset,
        std::array<Case, N> const& cases,
        std::optional<std::uint8_t> fixedScale = std::nullopt,
        bool viaClampVaultOutflow = false)
    {
        std::array<Number::RoundingMode, 4> const modes{
            Number::RoundingMode::ToNearest,
            Number::RoundingMode::Downward,
            Number::RoundingMode::Upward,
            Number::RoundingMode::TowardsZero,
        };

        for (auto const& c : cases)
        {
            testcase(c.name);

            auto const vault = makeVault(asset, c.assetsTotal, fixedScale);
            BEAST_EXPECTS(
                Number(vault->at(sfAssetsTotal)) == c.assetsTotal,
                std::string(c.name) +
                    ": assetsTotal is not a genuine on-grid STAmount value (associateAsset "
                    "changed it)");

            STAmount const delta{asset, c.delta};
            BEAST_EXPECTS(
                Number(delta) == c.delta,
                std::string(c.name) + ": delta is not a genuine on-grid STAmount value");

            std::optional<std::expected<STAmount, TER>> reference;
            for (auto const mode : modes)
            {
                NumberRoundModeGuard const rg(mode);
                auto const result = viaClampVaultOutflow ? clampVaultOutflow(vault, delta)
                                                         : clampToAssetsTotalScale(vault, delta);

                // The function must be insensitive to the caller's ambient
                // rounding mode: every mode must agree with the first one
                // tried.
                if (!reference)
                {
                    reference = result;
                }
                else
                {
                    BEAST_EXPECTS(
                        result.has_value() == reference->has_value(),
                        std::string(c.name) + ": result depends on ambient rounding mode");
                    if (result.has_value() && reference->has_value())
                    {
                        BEAST_EXPECTS(
                            *result == **reference,
                            std::string(c.name) + ": value depends on ambient rounding mode");
                    }
                    else if (!result.has_value() && !reference->has_value())
                    {
                        BEAST_EXPECTS(
                            result.error() == reference->error(),
                            std::string(c.name) + ": error depends on ambient rounding mode");
                    }
                }

                if (!c.expected)
                {
                    BEAST_EXPECTS(
                        !result.has_value(),
                        std::string(c.name) + ": expected tecPRECISION_LOSS, got success value " +
                            (result.has_value() ? result->getText() : std::string()));
                    if (!result.has_value())
                    {
                        BEAST_EXPECTS(
                            result.error() == tecPRECISION_LOSS,
                            std::string(c.name) + ": expected tecPRECISION_LOSS, got " +
                                transToken(result.error()));
                    }
                    continue;
                }

                // c.expected is guaranteed set here: the !c.expected case
                // above always continues to the next loop iteration.
                STAmount const expected{
                    asset,
                    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                    *c.expected,
                };
                if (!BEAST_EXPECTS(
                        result.has_value(),
                        std::string(c.name) + ": expected success (" + expected.getText() +
                            "), got " + transToken(result.error())))
                {
                    continue;
                }

                BEAST_EXPECTS(
                    *result == expected,
                    std::string(c.name) + ": expected " + expected.getText() + ", got " +
                        result->getText());

                // The result must always be positive...
                BEAST_EXPECT(Number(*result) > Number{0});

                // ...and never larger in magnitude than the requested delta.
                BEAST_EXPECT(abs(Number(*result)) <= abs(c.delta));

                // For IOU rows, re-flooring the result on the posterior grid
                // must be a no-op: the result is already exactly
                // representable at that scale.
                //
                // For debits this holds directly at postScale, because the
                // result IS roundToScale(magnitude, postScale, Downward) by
                // construction. For credits the result is
                // roundedPosterior - assetsTotal, where roundedPosterior
                // sits exactly on the postScale grid but assetsTotal sits on
                // its own (possibly finer) natural grid; the difference of a
                // multiple of 10^postScale and a multiple of 10^assetsScale
                // is only guaranteed exact at the FINER of the two scales.
                // Row 7 below ("overcredit fix across a scale boundary") is
                // exactly this case: assetsTotal's own scale (-15) is finer
                // than postScale (-14), so checking exactness at postScale
                // alone fails even though the implementation is correct.
                if (!asset.integral())
                {
                    bool const isDebit = c.delta.mantissa() < 0;
                    Number const posterior =
                        isDebit ? c.assetsTotal - Number(*result) : c.assetsTotal + Number(*result);
                    int const postScale = scale(posterior, asset);
                    int const checkScale =
                        isDebit ? postScale : std::min(postScale, scale(c.assetsTotal, asset));
                    STAmount const reFloored =
                        roundToScale(*result, checkScale, Number::RoundingMode::Downward);
                    BEAST_EXPECTS(
                        reFloored == *result,
                        std::string(c.name) + ": result " + result->getText() +
                            " is not exact on the posterior grid (scale " +
                            std::to_string(checkScale) + ")");
                }
            }
        }
    }

    // Pins the Number mantissa regime this suite relies on. Under Large330,
    // a 19-digit mantissa (max 10^19-1) is exact where a legacy 16-digit
    // ("Small", max 10^16-1) regime would have to round it down to 16
    // significant digits, changing both mantissa and exponent.
    void
    testProbeLarge330Regime()
    {
        testcase("probe: default Number regime is Large330 (19-digit mantissa)");

        BEAST_EXPECT(Number::getMantissaScale() == MantissaRange::MantissaScale::Large330);

        // std::numeric_limits<std::int64_t>::max(), 19 significant digits.
        // This is already inside Large330's [10^18, 10^19-1] range, so
        // constructing it is a no-op; under "Small" it would have to lose
        // its low 3 digits.
        Number const probe{9'223'372'036'854'775'807LL, 0};
        BEAST_EXPECT(probe.mantissa() == 9'223'372'036'854'775'807LL);
        BEAST_EXPECT(probe.exponent() == 0);
    }

    // -------------------------------------------------------------------
    // IOU debits (delta negative).
    // -------------------------------------------------------------------
    void
    testIouDebits(Asset const& iou)
    {
        std::array<Case, 5> const cases{
            Case{
                // T = 1000000.000000005, delta = -1e-9.
                // Posterior = 1000000.000000004, still 16 significant
                // digits at exponent -9 (no rounding, no decade change).
                // postScale = -9. magnitude 1e-9 has its own exponent -24
                // (finer than -9), so it must be actually floored: 1e-9 is
                // exactly 1 ULP at scale -9, so flooring is a no-op.
                .name = "IOU debit: on-grid, same decade",
                .assetsTotal = Number{1'000'000'000'000'005LL, -9},
                .delta = Number{-1, -9},
                .expected = Number{1, -9},
            },
            Case{
                // T = 1000000, delta = -7.3e-10.
                // Posterior = 999999.99999999927 exactly (17 significant
                // digits: 15 nines, then "27"). Rounding to 16 digits
                // (ToNearest) rounds the trailing "...92.7" up to
                // "...93", giving mantissa 9999999999999993 at exponent
                // -10 -- postScale = -10, ONE DIGIT FINER than the naive
                // "posterior stays in T's decade at -9" guess, because
                // subtracting anything positive from an exact power-of-ten
                // total necessarily drops into the next lower decade
                // (1000000 has 7 integer digits, 999999.x has 6).
                // At scale -10 the ULP is 1e-10, and floor(7.3) = 7, so
                // the debit is NOT sub-ULP: it floors to 7e-10, not to
                // zero. See discrepancy note in the report.
                .name = "IOU debit: sub-ULP at the naive scale, but not at the true postScale",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{-73, -11},
                .expected = Number{7, -10},
            },
            Case{
                // T = 1000000, delta = -5.3e-9.
                // Posterior = 999999.9999999947 exactly -- this needs only
                // 16 significant digits (14 nines, then "47"), so it is
                // exactly representable with NO rounding at exponent -10.
                // postScale = -10 (again one digit finer than T's own -9,
                // for the same power-of-ten-boundary reason as the row
                // above). At that grid 5.3e-9 is exactly 53 ULPs (integer),
                // so it floors to itself, unchanged.
                .name = "IOU debit: exact at the true (finer) postScale",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{-53, -10},
                .expected = Number{53, -10},
            },
            Case{
                // T = 1.000000000000000, delta = -7.3e-16.
                // Posterior = 0.99999999999999927 exactly (17 significant
                // digits: 15 nines then "27"). Rounding to 16 digits
                // (ToNearest) gives mantissa 9999999999999993 at exponent
                // -16 -- postScale = -16. At that grid, 7.3e-16 is 7.3
                // ULPs (not integral), so it floors to 7e-16, not to
                // itself. See discrepancy note in the report.
                .name = "IOU debit: decade-crossing debit, floored (not exact) at finer grid",
                .assetsTotal = Number{1, 0},
                .delta = Number{-73, -17},
                .expected = Number{7, -16},
            },
            Case{
                // T = 1000000, delta = -999999.9999999999 (9.999999999999999e5).
                // Posterior = 0.0000000001 = 1e-10 exactly. postScale is
                // the exponent of 1e-10 as a canonical STAmount, i.e. -25 --
                // far finer than the magnitude's own exponent (-10).
                // roundToScale short-circuits ("value.exponent() >= scale")
                // and returns the magnitude unchanged.
                .name = "IOU debit: near-total debit, unchanged (finer postScale than magnitude)",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{-9'999'999'999'999'999LL, -10},
                .expected = Number{9'999'999'999'999'999LL, -10},
            },
        };

        runCases(iou, cases);
    }

    // -------------------------------------------------------------------
    // IOU credits (delta positive).
    // -------------------------------------------------------------------
    void
    testIouCredits(Asset const& iou)
    {
        std::array<Case, 6> const cases{
            Case{
                // T = 1000000, delta = +2e-9. Posterior = 1000000.000000002,
                // exactly 16 significant digits at exponent -9
                // (postScale = -9, unchanged from T -- addition never
                // crosses below the 1e6 boundary the way subtraction does).
                // magnitude is already exact at that scale, so it passes
                // through unchanged.
                .name = "IOU credit: on-grid",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{2, -9},
                .expected = Number{2, -9},
            },
            Case{
                // T = 9.999999999999999, delta = +5.
                // Exact posterior = 14.999999999999999 (17 significant
                // digits: "14" then 15 nines). postScale is computed under
                // ToNearest at the Number (19-digit) level: normalized
                // mantissa 1499999999999999900 (exponent -17) divided by
                // 1000 (to reach 16-digit IOU precision) gives
                // 1499999999999999.9, which rounds UP to 1500000000000000
                // -- i.e. exactly 15, at exponent -14. postScale = -14.
                // Downward-guarded posterior (exact, no rounding needed
                // since 17 digits < 19): 14.999999999999999. Flooring THAT
                // to 16 digits at scale -14 (Downward) gives
                // 1499999999999999 * 10^-14 = 14.99999999999999 (postScale
                // already matches the STAmount's own exponent, so no
                // further roundToScale is applied).
                // actualDelta = 14.99999999999999 - 9.999999999999999
                //             = 4.999999999999991.
                // This mirrors testBugVaultDepositOvercreditsAcrossScaleBoundary
                // in VaultBugs_test.cpp (same seed/deposit values), which
                // asserts post-fix credited <= paid rather than an exact
                // number; this row pins the exact value.
                .name = "IOU credit: overcredit fix across a scale boundary",
                .assetsTotal = Number{9'999'999'999'999'999LL, -15},
                .delta = Number{5, 0},
                .expected = Number{4'999'999'999'999'991LL, -15},
            },
            Case{
                // Finding-1 regression: T = 1000000, delta = +9.999999999999999e-10.
                // The exact sum needs ~25 significant digits (1000000 at
                // position 6, delta's last digit at position -25), far
                // beyond Number's 19-digit mantissa.
                //
                // postScale (computed under ToNearest): the digits of delta
                // that land within the 19-digit window (positions -10..-12,
                // "999") plus an all-nines remainder below position -12
                // round UP under ToNearest, carrying all the way through
                // the intervening zeros: the sum rounds to exactly
                // 1000000.000000001, i.e. postScale = -9.
                //
                // But the credit branch computes the *posterior* under a
                // Downward guard, not ToNearest: positions -10..-12 stay
                // "999" (no carry), giving posterior = 1000000.000000000999
                // exactly. Flooring that (Downward) to scale -9 truncates
                // the "999" entirely, landing back on exactly 1000000 --
                // i.e. the same as T. actualDelta = 0 => tecPRECISION_LOSS.
                // This is the ambient-rounding leak the Downward guard on
                // the credit-side sum exists to close; this row is a
                // regression test that the guard is doing its job.
                .name = "IOU credit: Finding-1 regression, ToNearest sum would overcredit",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{9'999'999'999'999'999LL, -25},
                .expected = std::nullopt,
            },
            Case{
                // Same shape as the row above, but delta = +9.995e-10 is a
                // 19-digit half-even tie at the position-(-12) cusp: the
                // remainder below the retained "999" digits is exactly
                // 0.5 ULP, and ToNearest ties-to-even rounds the (odd) "9"
                // up, carrying the same way. Downward-guarded posterior
                // still truncates to "...000999" and floors back to T, so
                // the outcome is identical: tecPRECISION_LOSS.
                .name = "IOU credit: Finding-1 regression, 19-digit half-even tie",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{9'995, -13},
                .expected = std::nullopt,
            },
            Case{
                // T = 0, delta = +3.7e-5. Posterior grid is delta's own
                // scale (postScale = -20, the canonical exponent of
                // 3.7e-5), so the magnitude is trivially unchanged.
                .name = "IOU credit: zero-total vault",
                .assetsTotal = Number{0},
                .delta = Number{37, -6},
                .expected = Number{37, -6},
            },
            Case{
                // T = 1000000, delta = +4e-10. Exact sum needs 17
                // significant digits (leading "1" at position 6, trailing
                // "4" at position -10); rounding to 16 digits drops the "4"
                // entirely (0.4 ULP at scale -9 rounds down under both
                // ToNearest and Downward), so postScale = -9 and the
                // Downward-guarded posterior floors straight back to T.
                // actualDelta = 0 => tecPRECISION_LOSS.
                .name = "IOU credit: sub-ULP credit",
                .assetsTotal = Number{1'000'000, 0},
                .delta = Number{4, -10},
                .expected = std::nullopt,
            },
        };

        runCases(iou, cases);
    }

    // -------------------------------------------------------------------
    // Integral assets (XRP, MPT): rounding is a no-op, magnitude is
    // returned unchanged and positive regardless of delta's sign. This is
    // a regression test for a signed-return bug: the function must not
    // hand back a negative delta for a debit.
    // -------------------------------------------------------------------
    void
    testIntegralAssets(Asset const& mpt, Asset const& xrp)
    {
        std::array<Case, 2> const mptCases{
            Case{
                .name = "MPT debit: magnitude is positive, not the signed delta",
                .assetsTotal = Number{1'000'000},
                .delta = Number{-5},
                .expected = Number{5},
            },
            Case{
                .name = "MPT credit: unchanged",
                .assetsTotal = Number{1'000'000},
                .delta = Number{7},
                .expected = Number{7},
            },
        };
        runCases(mpt, mptCases);

        std::array<Case, 2> const xrpCases{
            Case{
                .name = "XRP debit: magnitude is positive, not the signed delta",
                .assetsTotal = Number{100'000},
                .delta = Number{-3},
                .expected = Number{3},
            },
            Case{
                .name = "XRP credit: unchanged",
                .assetsTotal = Number{100'000},
                .delta = Number{10},
                .expected = Number{10},
            },
        };
        runCases(xrp, xrpCases);
    }

    // -------------------------------------------------------------------
    // FixedPrecision vaults, credits: clampToAssetsTotalScale takes the
    // roundToPosteriorVaultScale branch instead of the Legacy/CashBasis
    // scale()-of-the-sum branch; it is FixedPrecision's only credit path
    // (VaultDeposit). All rows below use a Scale-6 vault (baseScale -6)
    // with assetsTotal already sitting on that grid, so TowardsZero-
    // truncating delta itself to scale -6 is the whole story: no case
    // here forces liveScale to coarsen past baseScale (that scenario needs
    // a non-unit share price and is exercised by
    // VaultFixedPrecision_test.cpp's testPartialTowardZeroRounding / dust
    // tests through real transactions instead).
    // -------------------------------------------------------------------
    void
    testFixedPrecisionCredit(Asset const& iou)
    {
        std::uint8_t const fixedScale = 6;
        Number const onGrid{3'234'567, -6};  // 3.234567, exact at scale -6.

        std::array<Case, 3> const cases{
            Case{
                // delta already exact at the base grid: passes through
                // unchanged, same as a Legacy on-grid credit.
                .name = "FixedPrecision credit: exact on the base grid",
                .assetsTotal = onGrid,
                .delta = Number{2, -6},
                .expected = Number{2, -6},
            },
            Case{
                // delta = +2.3 base units, truncates to 2 base units.
                .name = "FixedPrecision credit: truncated toward zero on the base grid",
                .assetsTotal = onGrid,
                .delta = Number{23, -7},
                .expected = Number{2, -6},
            },
            Case{
                // delta = +0.4 base units: sub-ULP at the fixed grid, so
                // TowardsZero truncates it entirely to zero.
                .name = "FixedPrecision credit: sub-ULP dust rejected at the base grid",
                .assetsTotal = onGrid,
                .delta = Number{4, -7},
                .expected = std::nullopt,
            },
        };

        runCases(iou, cases, fixedScale);
    }

    // -------------------------------------------------------------------
    // FixedPrecision vaults, debits: outflows (VaultWithdraw, VaultClawback)
    // never reach clampToAssetsTotalScale's FixedPrecision branch, which
    // only accepts non-negative deltas; they go through the public
    // clampVaultOutflow dispatcher instead, which rounds at
    // AssetsAvailable's own posterior scale (clampToAvailableScale). These
    // rows pin the same truncation behavior through that entry point.
    // -------------------------------------------------------------------
    void
    testFixedPrecisionDebit(Asset const& iou)
    {
        std::uint8_t const fixedScale = 6;
        Number const onGrid{3'234'567, -6};  // 3.234567, exact at scale -6.

        std::array<Case, 3> const cases{
            Case{
                // delta already exact at the base grid: passes through
                // unchanged, same as a Legacy on-grid debit.
                .name = "FixedPrecision debit: exact on the base grid",
                .assetsTotal = onGrid,
                .delta = Number{-1, -6},
                .expected = Number{1, -6},
            },
            Case{
                // delta = -1.7 base units. TowardsZero truncates the
                // magnitude to 1 base unit -- this is the "books the
                // truncated amount" behavior VaultFixedPrecision_test's
                // testPartialTowardZeroRounding exercises end-to-end via
                // VaultWithdraw; this row pins it at the helper level.
                .name = "FixedPrecision debit: truncated toward zero on the base grid",
                .assetsTotal = onGrid,
                .delta = Number{-17, -7},
                .expected = Number{1, -6},
            },
            Case{
                // delta = -0.3 base units: sub-ULP at the fixed grid, so
                // TowardsZero truncates it entirely to zero.
                .name = "FixedPrecision debit: sub-ULP dust rejected at the base grid",
                .assetsTotal = onGrid,
                .delta = Number{-3, -7},
                .expected = std::nullopt,
            },
        };

        runCases(iou, cases, fixedScale, /* viaClampVaultOutflow */ true);
    }

    // -------------------------------------------------------------------
    // Share conversions with and without fixLendingProtocolV1_2.
    // -------------------------------------------------------------------

    // A vault under test: its asset, and its Scale when it is FixedPrecision.
    struct VaultSetup
    {
        char const* label = nullptr;
        Asset asset;
        std::optional<std::uint8_t> fixedScale = std::nullopt;
    };

    enum class Conversion {
        AssetsToSharesDeposit,
        SharesToAssetsDeposit,
        SharesToAssetsWithdraw,
        AssetsToSharesWithdraw,
    };

    // One conversion of amount (assets for the assets-to-shares conversions,
    // shares otherwise) on a vault holding assetsTotal, of which
    // lossUnrealized is an unrealized loss, with sharesTotal shares
    // outstanding.
    struct ConversionCase
    {
        char const* name = nullptr;
        Conversion conversion = Conversion::SharesToAssetsDeposit;
        WaiveUnrealizedLoss waive = WaiveUnrealizedLoss::No;
        Number assetsTotal;
        std::uint64_t sharesTotal = 0;
        Number lossUnrealized = Number{0};
        Number amount;
        Number withoutFix;
        Number withFix;
    };

    static std::pair<std::shared_ptr<SLE>, std::shared_ptr<SLE>>
    makeVaultAndIssuance(VaultSetup const& setup, MPTID const& shareMPT, ConversionCase const& row)
    {
        auto const vault = makeVault(setup.asset, row.assetsTotal, setup.fixedScale);
        vault->at(sfShareMPTID) = shareMPT;
        vault->at(sfLossUnrealized) = row.lossUnrealized;
        if (setup.fixedScale)
        {
            // The loss sits in deployed assets.
            vault->at(sfAssetsAvailable) = row.assetsTotal - row.lossUnrealized;
            vault->at(sfAssetsDeployed) = row.lossUnrealized;
        }
        auto const issuance = std::make_shared<SLE>(keylet::mptokenIssuance(shareMPT));
        issuance->at(sfOutstandingAmount) = row.sharesTotal;
        return {vault, issuance};
    }

    // Runs each case on a vault set up as given, with and without
    // fixLendingProtocolV1_2. A FixedPrecision vault can exist without the
    // fix, under featureLendingProtocolV1_3.
    void
    checkConversions(
        VaultSetup const& setup,
        MPTID const& shareMPT,
        std::span<ConversionCase const> cases)
    {
        // Rules keeps a reference to its presets.
        std::unordered_set<UInt256, beast::Uhash<>> const noPresets;
        std::unordered_set<UInt256, beast::Uhash<>> const fixPresets{fixLendingProtocolV1_2};
        Rules const withoutFix{noPresets};
        Rules const withFix{fixPresets};

        for (auto const& row : cases)
        {
            auto const [vault, issuance] = makeVaultAndIssuance(setup, shareMPT, row);
            bool const assetsIn = row.conversion == Conversion::AssetsToSharesDeposit ||
                row.conversion == Conversion::AssetsToSharesWithdraw;
            Asset const resultAsset = assetsIn ? Asset{MPTIssue{shareMPT}} : setup.asset;
            STAmount const amount = assetsIn ? STAmount{setup.asset, row.amount}
                                             : STAmount{MPTIssue{shareMPT}, row.amount};

            auto const convert = [&](Rules const& rules) {
                if (row.conversion == Conversion::AssetsToSharesDeposit)
                    return assetsToSharesDeposit(vault, issuance, amount, rules);
                if (row.conversion == Conversion::SharesToAssetsDeposit)
                    return sharesToAssetsDeposit(vault, issuance, amount, rules);
                if (row.conversion == Conversion::SharesToAssetsWithdraw)
                    return sharesToAssetsWithdraw(vault, issuance, amount, rules, row.waive);
                return assetsToSharesWithdraw(
                    vault, issuance, amount, rules, TruncateShares::Yes, row.waive);
            };
            auto const check = [&](Rules const& rules, Number const& expected, char const* label) {
                auto const result = convert(rules);
                if (!BEAST_EXPECTS(
                        result.has_value(), std::format("{}: no result {}", row.name, label)))
                    return;
                STAmount const want{resultAsset, expected};
                BEAST_EXPECTS(
                    *result == want,
                    std::format(
                        "{}: {} {}, expected {}",
                        row.name,
                        result->getText(),
                        label,
                        want.getText()));
            };

            check(withoutFix, row.withoutFix, "without the fix");
            check(withFix, row.withFix, "with the fix");
        }
    }

    // VaultDeposit mints assetsToSharesDeposit shares for a deposit and
    // charges sharesToAssetsDeposit for them. Without the fix the charge is
    // rounded to nearest, so at a non-unit exchange rate it can fall below
    // the minted shares' fair value, diluting the other shareholders. With
    // the fix it is the fair value rounded up, and the minted shares are the
    // exact quotient rounded down.
    void
    testDepositRoundingFavorsVault(VaultSetup const& setup, MPTID const& shareMPT)
    {
        testcase(
            std::format("Deposit: share-to-asset rounding favors the vault ({})", setup.label));

        auto const cases = std::to_array<ConversionCase>({
            {
                // 100 / 3 = 33.33, and 33 * 3 = 99 < 100.
                .name = "one share at 100/3 is charged in full",
                .conversion = Conversion::SharesToAssetsDeposit,
                .assetsTotal = Number{100},
                .sharesTotal = 3,
                .amount = Number{1},
                .withoutFix = Number{33},
                .withFix = Number{34},
            },
            {
                // 66.67 already rounds up to nearest: the fix never lowers a
                // charge.
                .name = "two shares at 100/3 round up either way",
                .conversion = Conversion::SharesToAssetsDeposit,
                .assetsTotal = Number{100},
                .sharesTotal = 3,
                .amount = Number{2},
                .withoutFix = Number{67},
                .withFix = Number{67},
            },
            {
                .name = "an exact rate is unchanged",
                .conversion = Conversion::SharesToAssetsDeposit,
                .assetsTotal = Number{100},
                .sharesTotal = 4,
                .amount = Number{2},
                .withoutFix = Number{50},
                .withFix = Number{50},
            },
            {
                // 1'000'003 * 7 / 999'983 = 7.00014...
                .name = "a large rate is charged its ceiling",
                .conversion = Conversion::SharesToAssetsDeposit,
                .assetsTotal = Number{1'000'003},
                .sharesTotal = 999'983,
                .amount = Number{7},
                .withoutFix = Number{7},
                .withFix = Number{8},
            },
            {
                // 3 * 50 / 100 = 1.5 shares.
                .name = "50 assets at 100/3 mint one share",
                .conversion = Conversion::AssetsToSharesDeposit,
                .assetsTotal = Number{100},
                .sharesTotal = 3,
                .amount = Number{50},
                .withoutFix = Number{1},
                .withFix = Number{1},
            },
        });
        checkConversions(setup, shareMPT, cases);

        // 5e18 * 123'456'789 / (5e18 + 1) = 123'456'788.99999999997..., which
        // rounds to a whole share at Number's 19 digits. 5e18 drops is beyond
        // XRP's supply.
        if (setup.asset.native())
            return;
        auto const justShort = std::to_array<ConversionCase>({
            {
                .name = "a deposit just short of a share is not rounded up to it",
                .conversion = Conversion::AssetsToSharesDeposit,
                .assetsTotal = Number{5'000'000'000'000'000'001},
                .sharesTotal = 5'000'000'000'000'000'000,
                .amount = Number{123'456'789},
                .withoutFix = Number{123'456'789},
                .withFix = Number{123'456'788},
            },
        });
        checkConversions(setup, shareMPT, justShort);
    }

    // The mirror case: VaultWithdraw pays sharesToAssetsWithdraw for the
    // shares it burns. Without the fix the payout is rounded to nearest, so
    // it can exceed the burned shares' fair value. With the fix it is the
    // fair value rounded down.
    void
    testWithdrawRoundingFavorsVault(VaultSetup const& setup, MPTID const& shareMPT)
    {
        testcase(
            std::format("Withdraw: share-to-asset rounding favors the vault ({})", setup.label));

        auto const cases = std::to_array<ConversionCase>({
            {
                // 33.33 already rounds down to nearest.
                .name = "one share at 100/3 rounds down either way",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .assetsTotal = Number{100},
                .sharesTotal = 3,
                .amount = Number{1},
                .withoutFix = Number{33},
                .withFix = Number{33},
            },
            {
                // 66.67, and 67 * 3 = 201 > 200.
                .name = "two shares at 100/3 are not overpaid",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .assetsTotal = Number{100},
                .sharesTotal = 3,
                .amount = Number{2},
                .withoutFix = Number{67},
                .withFix = Number{66},
            },
            {
                .name = "an exact rate is unchanged",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .assetsTotal = Number{100},
                .sharesTotal = 4,
                .amount = Number{2},
                .withoutFix = Number{50},
                .withFix = Number{50},
            },
            {
                // 1'000'003 * 3 / 7 = 428'572.71...
                .name = "a large rate is paid its floor",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .assetsTotal = Number{1'000'003},
                .sharesTotal = 7,
                .amount = Number{3},
                .withoutFix = Number{428'573},
                .withFix = Number{428'572},
            },
            {
                // 7 * 4 / 30 = 0.93 floors to zero, which VaultWithdraw
                // refuses for a non-final withdrawal.
                .name = "shares worth less than one unit pay nothing",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .assetsTotal = Number{7},
                .sharesTotal = 30,
                .amount = Number{4},
                .withoutFix = Number{1},
                .withFix = Number{0},
            },
        });
        checkConversions(setup, shareMPT, cases);
    }

    // An impaired loan leaves LossUnrealized on the vault. Unless it is
    // waived, both withdraw conversions value the vault at AssetsTotal -
    // LossUnrealized. These cases check each conversion picks the right
    // total for each WaiveUnrealizedLoss value and still rounds in the
    // vault's favor.
    void
    testWithdrawWithUnrealizedLoss(VaultSetup const& setup, MPTID const& shareMPT)
    {
        testcase(std::format("Withdraw with unrealized loss ({})", setup.label));

        // AssetsTotal 100 with 9 unrealized: 91 if the loss counts, 100 if it
        // is waived.
        Number const total{100};
        std::uint64_t const shares = 3;
        Number const loss{9};
        // 1'000'000'000'000'016 - 9 is the share count, so with the loss
        // counted the price is exactly 1. Waived, 123'456'789 shares are worth
        // 123'456'789.00000111, which still floors to 123'456'789.
        Number const largeTotal{1'000'000'000'000'016};
        std::uint64_t const largeShares = 1'000'000'000'000'007;
        Number const offered{123'456'789};

        auto const cases = std::to_array<ConversionCase>({
            {
                // 91 * 2 / 3 = 60.67.
                .name = "two shares, loss counted",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .waive = WaiveUnrealizedLoss::No,
                .assetsTotal = total,
                .sharesTotal = shares,
                .lossUnrealized = loss,
                .amount = Number{2},
                .withoutFix = Number{61},
                .withFix = Number{60},
            },
            {
                // 100 * 2 / 3 = 66.67.
                .name = "two shares, loss waived",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .waive = WaiveUnrealizedLoss::Yes,
                .assetsTotal = total,
                .sharesTotal = shares,
                .lossUnrealized = loss,
                .amount = Number{2},
                .withoutFix = Number{67},
                .withFix = Number{66},
            },
            {
                // 3 * 64 / 91 = 2.11 shares.
                .name = "64 assets, loss counted",
                .conversion = Conversion::AssetsToSharesWithdraw,
                .waive = WaiveUnrealizedLoss::No,
                .assetsTotal = total,
                .sharesTotal = shares,
                .lossUnrealized = loss,
                .amount = Number{64},
                .withoutFix = Number{2},
                .withFix = Number{2},
            },
            {
                // 3 * 64 / 100 = 1.92 shares.
                .name = "64 assets, loss waived",
                .conversion = Conversion::AssetsToSharesWithdraw,
                .waive = WaiveUnrealizedLoss::Yes,
                .assetsTotal = total,
                .sharesTotal = shares,
                .lossUnrealized = loss,
                .amount = Number{64},
                .withoutFix = Number{1},
                .withFix = Number{1},
            },
            {
                .name = "large totals, shares, loss counted",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .waive = WaiveUnrealizedLoss::No,
                .assetsTotal = largeTotal,
                .sharesTotal = largeShares,
                .lossUnrealized = loss,
                .amount = offered,
                .withoutFix = offered,
                .withFix = offered,
            },
            {
                .name = "large totals, shares, loss waived",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .waive = WaiveUnrealizedLoss::Yes,
                .assetsTotal = largeTotal,
                .sharesTotal = largeShares,
                .lossUnrealized = loss,
                .amount = offered,
                .withoutFix = offered,
                .withFix = offered,
            },
            {
                .name = "large totals, assets, loss counted",
                .conversion = Conversion::AssetsToSharesWithdraw,
                .waive = WaiveUnrealizedLoss::No,
                .assetsTotal = largeTotal,
                .sharesTotal = largeShares,
                .lossUnrealized = loss,
                .amount = offered,
                .withoutFix = offered,
                .withFix = offered,
            },
        });
        checkConversions(setup, shareMPT, cases);
    }

    // A FixedPrecision vault rounds a share-to-asset conversion to its Scale,
    // which only changes the result for an IOU. With AssetsTotal 100 and
    // 3'000'000 shares outstanding, 1'000'000 shares are worth 33.333... and
    // 2'000'000 are worth 66.666.... Without the fix both are rounded to
    // nearest at 16 significant digits.
    void
    testFixedPrecisionConversionScale(Asset const& iou, MPTID const& shareMPT)
    {
        testcase("Share-to-asset conversions round to a FixedPrecision vault's Scale");

        std::uint8_t const fixedScale = 6;
        auto const cases = std::to_array<ConversionCase>({
            {
                .name = "deposit charge rounds up at Scale 6",
                .conversion = Conversion::SharesToAssetsDeposit,
                .assetsTotal = Number{100},
                .sharesTotal = 3'000'000,
                .amount = Number{1'000'000},
                .withoutFix = Number{3'333'333'333'333'333, -14},
                .withFix = Number{33'333'334, -6},
            },
            {
                .name = "withdraw payout rounds down at Scale 6",
                .conversion = Conversion::SharesToAssetsWithdraw,
                .assetsTotal = Number{100},
                .sharesTotal = 3'000'000,
                .amount = Number{2'000'000},
                .withoutFix = Number{6'666'666'666'666'667, -14},
                .withFix = Number{66'666'666, -6},
            },
        });
        checkConversions(
            {.label = "IOU, FixedPrecision", .asset = iou, .fixedScale = fixedScale},
            shareMPT,
            cases);
    }

public:
    void
    run() override
    {
        testProbeLarge330Regime();

        test::jtx::Account const issuer{"issuer"};
        Issue const iou{toCurrency("USD"), issuer.id()};
        MPTIssue const mpt{makeMptID(1, issuer.id())};
        Issue const xrp = xrpIssue();

        testIouDebits(iou);
        testIouCredits(iou);
        testIntegralAssets(mpt, xrp);
        testFixedPrecisionCredit(iou);
        testFixedPrecisionDebit(iou);

        MPTID const shareMPT = makeMptID(2, issuer.id());
        auto const setups = std::to_array<VaultSetup>({
            {.label = "MPT, Legacy", .asset = mpt},
            {.label = "XRP, Legacy", .asset = xrp},
            {.label = "MPT, FixedPrecision", .asset = mpt, .fixedScale = std::uint8_t{0}},
        });
        for (auto const& setup : setups)
        {
            testDepositRoundingFavorsVault(setup, shareMPT);
            testWithdrawRoundingFavorsVault(setup, shareMPT);
            testWithdrawWithUnrealizedLoss(setup, shareMPT);
        }
        testFixedPrecisionConversionScale(iou, shareMPT);
    }
};

BEAST_DEFINE_TESTSUITE(VaultHelpers, app, xrpl);

}  // namespace xrpl
