/**
 * GTest unit tests for MetricsRegistry.
 *
 *  Six groups. The first four drive the pure static helpers, which are
 *  constexpr inline in the header and so need nothing on the link line. The
 *  last two drive a real registry object.
 *
 *  1. sanitiseHandler() — the `handler` label sanitiser.
 *
 *  2. scaledMean() — the guarded-division helper behind every derived mean
 *     on the nodestore_state gauge.
 *
 *  3. parseLedgerRange() — reads one segment of the complete-ledger range
 *     string the complete_ledgers gauge publishes. The last case drives the
 *     real producer, xrpl::to_string(RangeSet), rather than restating its
 *     format.
 *
 *  4. daysUntil() — the signed deadline arithmetic behind unl_expiry_days.
 *     NetClock counts seconds in a uint32_t, so the interesting cases are the
 *     ones on the far side of the deadline, where an unsigned subtraction
 *     wraps to about 49,700 days instead of going negative.
 *
 *  5. The registry lifecycle — construction, stop(), and the record and
 *     increment methods. Every test here runs in **both** builds: the core
 *     is compiled into xrpl.libxrpl, which this binary links either way, so
 *     with telemetry on these tests drive a real OTel pipeline and with it
 *     off they drive the no-op stubs. An assertion that holds in only one
 *     build carries its own #ifdef and says which build it pins.
 *
 *  6. The zero start. The constructor puts every parity counter it creates
 *     at 0 for each label value, so a later event shows under increase().
 *     These tests read the exported points back, so they need telemetry on.
 *
 * What group 5 pins about stop(), and what it does not:
 *
 * stop() stores Phase::Stopped before it destroys the SDK provider, and every
 * record method reads that phase through recording() first. Without the store,
 * a record carrying a first-seen attribute set would reach an
 * AggregationConfig that the destroyed View owned. The tests below assert that
 * the gate is shut after stop() and that a record past it is inert. That pins
 * the gate. It does not prove the memory is safe: with no sanitizer, a read of
 * freed memory can still pass. A sanitizer build running these same tests is
 * what would catch a regression in the memory itself.
 *
 * Two tests in group 4 assert on the class surface rather than on behaviour:
 * `state_changes_total` has no registry-owned increment method, and `meter()`
 * is not a member in a telemetry-off build. Both read the surface with a
 * `requires` expression, so the compiler decides the property and the test
 * reports it.
 *
 * The observable gauges are not part of this class, and this binary links
 * xrpl.libxrpl only, so no gauge value can be observed here. Those values are
 * asserted where the gauges live.
 */

// cspell:ignore Wmissing
// A comment below names the compiler flag -Wmissing-designated-field-initializers.
// cspell's compound-word splitter emits the subword "Wmissing"; ignore it here.

#include <xrpl/telemetry/MetricsRegistry.h>

#include <xrpl/basics/RangeSet.h>
#include <xrpl/basics/chrono.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using xrpl::telemetry::MetricsRegistry;

/**
 * Every job name reaching the JobQueue in non-test code that
 * sanitiseHandler() must return unchanged, i.e. every one consisting solely
 * of ASCII letters.
 *
 * How to re-derive this set (it is read off the source, not off docs):
 *
 *  1. Enumerate the four surfaces that put a name into the JobQueue,
 *     excluding `src/test/` and `src/tests/`:
 *       - `JobQueue::addJob`
 *       - `JobQueue::postCoro` (its `name` becomes `Coro::name_`, which
 *         `Coro::post()` hands to `addRefCountedJob`)
 *       - `LedgerMaster::newPFWork`, a thin `addJob` wrapper
 *       - each `TimeoutCounter` subclass's `.jobName =` designated
 *         initialiser, consumed by `TimeoutCounter::queueJob()`'s `addJob`
 *     `addRefCountedJob` is private and has only those callers, so the four
 *     surfaces close the set.
 *  2. Resolve each `name` argument to the literal(s) it can hold. Most are
 *     literals written in place, but four call sites pass a variable and
 *     must be traced back:
 *       - `PeerImp.cpp` passes a local `std::string const name =
 *         isTrusted ? "ChkTrust" : "ChkUntrust";`, so one call site
 *         contributes *two* names. Neither literal appears at an `addJob`
 *         call site, which is why a grep of `addJob` alone misses them.
 *       - `LedgerMaster::newPFWork` forwards its own `char const* name`
 *         parameter; its three callers supply the three `PthFind*` literals.
 *       - `TimeoutCounter` forwards `queueJobParameter_.jobName`, set by a
 *         `.jobName =` designated initialiser in each of its five
 *         subclasses.
 *       - `Coro::post()` forwards `name_`, set from `postCoro`'s argument.
 *  3. Keep the names that satisfy sanitiseHandler()'s rule — non-empty and
 *     all ASCII letters. Everything else belongs in kFoldToOtherHandlers.
 *
 * Note what step 3 excludes. Two call sites compose the name at runtime from
 * a literal prefix and a ledger sequence: `"Pub" + std::to_string(seq)` and
 * `"OB" + std::to_string(seq % 1000000000)`. The bare prefixes `"Pub"` and
 * `"OB"` are all letters, but they are never what reaches the JobQueue — the
 * *composed* form is, and it always carries digits. So they are absent here
 * and their composed forms appear in kFoldToOtherHandlers instead.
 *
 * `JobQueue::makeLoadEvent` is deliberately out of scope: its `name` feeds
 * `LoadEvent`/`LoadMonitor`, neither of which reaches MetricsRegistry, so
 * names like `"cmd:" + method` never become a `handler` label value.
 *
 * Asserting on the real list is the point of the test: it proves the
 * cardinality bound holds for the names actually in the binary, so a job
 * added later whose name breaks the rule shows up as a failure here rather
 * than as an unexplained `other` bucket on a dashboard.
 */
constexpr std::array kPassThroughHandlers = {
    std::string_view{"AcceptLedger"},     // RCLConsensus.cpp
    std::string_view{"AcqDone"},          // InboundLedger.cpp
    std::string_view{"AdvanceLedger"},    // LedgerMaster.cpp
    std::string_view{"ChkTrust"},         // PeerImp.cpp (local, ternary)
    std::string_view{"ChkUntrust"},       // PeerImp.cpp (local, ternary)
    std::string_view{"ComplAcquire"},     // TransactionAcquire.cpp
    std::string_view{"DoTxs"},            // PeerImp.cpp
    std::string_view{"GotFetchPack"},     // LedgerMaster.cpp
    std::string_view{"GotStaleData"},     // InboundLedgers.cpp
    std::string_view{"HandleHaveTxs"},    // PeerImp.cpp
    std::string_view{"HistTxStream"},     // NetworkOPs.cpp
    std::string_view{"InboundLedger"},    // InboundLedger.cpp (.jobName)
    std::string_view{"LedReplDelta"},     // LedgerDeltaAcquire.cpp (.jobName)
    std::string_view{"LedReplTask"},      // LedgerReplayTask.cpp (.jobName)
    std::string_view{"MakeFetchPack"},    // PeerImp.cpp
    std::string_view{"NObjStore"},        // NodeStoreScheduler.cpp
    std::string_view{"NetCluster"},       // NetworkOPs.cpp
    std::string_view{"NetHeart"},         // NetworkOPs.cpp
    std::string_view{"OnLedBuilt"},       // LedgerDeltaAcquire.cpp
    std::string_view{"ProcessLData"},     // InboundLedgers.cpp
    std::string_view{"PthFindNewLed"},    // LedgerMaster.cpp (newPFWork)
    std::string_view{"PthFindNewReq"},    // LedgerMaster.cpp (newPFWork)
    std::string_view{"PthFindOBDB"},      // LedgerMaster.cpp (newPFWork)
    std::string_view{"PubCons"},          // NetworkOPs.cpp
    std::string_view{"PubFee"},           // NetworkOPs.cpp
    std::string_view{"RPCSubSendThr"},    // RPCSub.cpp
    std::string_view{"RcvCheckTx"},       // PeerImp.cpp
    std::string_view{"RcvGetLedger"},     // PeerImp.cpp
    std::string_view{"RcvGetObjByHash"},  // PeerImp.cpp
    std::string_view{"RcvManifests"},     // PeerImp.cpp
    std::string_view{"RcvPeerData"},      // PeerImp.cpp
    std::string_view{"RcvProofPReq"},     // PeerImp.cpp
    std::string_view{"RcvReplDReq"},      // PeerImp.cpp
    std::string_view{"SkipListAcq"},      // SkipListAcquire.cpp (.jobName)
    std::string_view{"SubmitTxn"},        // NetworkOPs.cpp
    std::string_view{"TryFill"},          // LedgerMaster.cpp
    std::string_view{"TxAcq"},            // TransactionAcquire.cpp (.jobName)
    std::string_view{"TxBatchAsync"},     // NetworkOPs.cpp
    std::string_view{"TxBatchSync"},      // NetworkOPs.cpp
    std::string_view{"TxsToTxn"},         // ConsensusTransSetSF.cpp
    std::string_view{"WAL"},              // SociDB.cpp
    std::string_view{"checkPropose"},     // PeerImp.cpp (lowercase start)
    std::string_view{"sweep"},            // Application.cpp (all lowercase)
};

/**
 * Names that must fold to kHandlerOther.
 *
 * The first two are the composed forms of the only two dynamically built job
 * names in the tree: `"Pub" + std::to_string(ledger->seq())`
 * (LedgerPersistence.cpp) and
 * `"OB" + std::to_string(ledger->seq() % 1000000000)` (OrderBookDBImpl.cpp).
 * They are the reason the sanitiser exists — used raw they would mint a
 * Prometheus series per ledger — so realistic sequence values are used
 * rather than short placeholders. The sequence is unbounded at the `"Pub"`
 * site and masked to nine digits at the `"OB"` site, but a digit appears
 * either way (even `seq == 0` gives `"Pub0"`), so no reachable input at
 * either site can produce an all-letter name.
 *
 * The next five are static literals that already fail the rule today, so
 * the fallback is exercised by real code and not only by synthetic input.
 *
 * The remainder are the edge cases: empty, and one entry per disallowed
 * character class (space, digit, underscore, hyphen, non-ASCII byte). The
 * non-ASCII entry is UTF-8 'e-acute'; on a signed-char platform its lead
 * byte is negative, which the explicit ASCII range check rejects where a
 * locale-sensitive std::isalpha might not.
 */
constexpr std::array kFoldToOtherHandlers = {
    std::string_view{"Pub97531234"},  // dynamic: "Pub" + ledger seq
    std::string_view{"OB123456789"},  // dynamic: "OB" + ledger seq % 1e9
    std::string_view{"GetConsL1"},    // static, digit  (RCLConsensus.cpp)
    std::string_view{"GetConsL2"},    // static, digit  (RCLValidations.cpp)
    std::string_view{"gRPC-Client"},  // static, hyphen (GRPCServer.cpp)
    std::string_view{"RPC-Client"},   // static, hyphen (ServerHandler.cpp)
    std::string_view{"WS-Client"},    // static, hyphen (ServerHandler.cpp)
    std::string_view{""},             // empty
    std::string_view{"Rcv Ledger"},   // space
    std::string_view{"Handler7"},     // digit
    std::string_view{"Rcv_Ledger"},   // underscore
    std::string_view{"Rcv-Ledger"},   // hyphen
    std::string_view{"caf\xC3\xA9"},  // non-ASCII byte (UTF-8 e-acute)
};

/**
 * True when sanitiseHandler() returns each pass-through name unchanged.
 *
 * consteval so a regression is a compile error rather than a test failure:
 * the sanitiser is constexpr precisely so this bound can be checked without
 * running anything.
 */
consteval bool
allPassThroughUnchanged()
{
    return std::ranges::all_of(kPassThroughHandlers, [](auto const name) {
        return MetricsRegistry::sanitiseHandler(name) == name;
    });
}

/**
 * True when sanitiseHandler() maps every listed name to kHandlerOther.
 */
consteval bool
allFoldToOther()
{
    return std::ranges::all_of(kFoldToOtherHandlers, [](auto const name) {
        return MetricsRegistry::sanitiseHandler(name) == MetricsRegistry::kHandlerOther;
    });
}

// Compile-time guarantees. Duplicated at runtime below so a failure names
// the offending input instead of only pointing at the assertion.
static_assert(allPassThroughUnchanged());
static_assert(allFoldToOther());

// The pass-through set is every all-letter job-name literal in the tree: 43
// of them. Pinned so that adding or removing a job name without revisiting
// the label-cardinality budget fails the build here.
static_assert(kPassThroughHandlers.size() == 43);

/**
 * Total distinct `handler` label values reachable from the inputs above:
 * one per pass-through name plus the single shared kHandlerOther bucket.
 * This is the number the Prometheus cardinality budget is sized against.
 */
constexpr std::size_t kExpectedHandlerDomain = kPassThroughHandlers.size() + 1;
static_assert(kExpectedHandlerDomain == 44);

}  // namespace

TEST(MetricsRegistrySanitiseHandler, static_job_names_pass_through_unchanged)
{
    // Every all-letter job name in the tree survives sanitisation, so the
    // `handler` label keeps its attribution value for real producers.
    for (auto const name : kPassThroughHandlers)
    {
        EXPECT_EQ(MetricsRegistry::sanitiseHandler(name), name)
            << "job name should pass through unchanged: " << name;
        // Cause, not just state: it passed because it is not the fallback.
        EXPECT_NE(MetricsRegistry::sanitiseHandler(name), MetricsRegistry::kHandlerOther)
            << "job name wrongly folded to the fallback: " << name;
    }
}

TEST(MetricsRegistrySanitiseHandler, dynamic_and_non_letter_names_fold_to_other)
{
    // Negative path: everything that is not an all-letter name collapses
    // into exactly one bucket, which is what bounds the label domain.
    for (auto const name : kFoldToOtherHandlers)
    {
        EXPECT_EQ(MetricsRegistry::sanitiseHandler(name), MetricsRegistry::kHandlerOther)
            << "name should fold to the fallback: " << name;
    }
}

TEST(MetricsRegistrySanitiseHandler, empty_name_folds_to_other)
{
    // Called out separately because it is the one case the all-letter scan
    // cannot catch: std::ranges::all_of() is vacuously true on an empty
    // range, so the sanitiser needs its own emptiness check.
    EXPECT_EQ(MetricsRegistry::sanitiseHandler(std::string_view{}), MetricsRegistry::kHandlerOther);
    EXPECT_EQ(MetricsRegistry::sanitiseHandler(""), MetricsRegistry::kHandlerOther);
}

TEST(MetricsRegistrySanitiseHandler, fallback_value_is_the_shared_constant)
{
    // The fallback must be the constant the dashboards and the reference doc
    // are written against, not merely some non-empty string.
    EXPECT_EQ(MetricsRegistry::kHandlerOther, std::string_view{"other"});
    EXPECT_EQ(MetricsRegistry::kHandlerOther.size(), 5u);

    // "other" is itself all letters, so sanitising it is idempotent -- a
    // handler genuinely named "other" is indistinguishable from the bucket.
    EXPECT_EQ(
        MetricsRegistry::sanitiseHandler(MetricsRegistry::kHandlerOther),
        MetricsRegistry::kHandlerOther);
}

TEST(MetricsRegistrySanitiseHandler, output_domain_is_exactly_44_values)
{
    // The cardinality bound itself: over every input above -- 43 real job
    // names, 2 dynamic names, 5 non-conforming static names and 6 edge
    // cases -- the sanitiser can emit only 44 distinct label values (43
    // names plus the single "other" bucket).
    std::set<std::string_view> domain;
    for (auto const name : kPassThroughHandlers)
        domain.insert(MetricsRegistry::sanitiseHandler(name));
    for (auto const name : kFoldToOtherHandlers)
        domain.insert(MetricsRegistry::sanitiseHandler(name));

    EXPECT_EQ(domain.size(), kExpectedHandlerDomain);
    EXPECT_EQ(domain.size(), 44u);

    // State plus cause: the domain is the pass-through names and nothing
    // else besides the one fallback bucket.
    EXPECT_TRUE(domain.contains(MetricsRegistry::kHandlerOther));
    EXPECT_EQ(domain.size() - 1, kPassThroughHandlers.size());
    for (auto const name : kPassThroughHandlers)
        EXPECT_TRUE(domain.contains(name)) << "missing from domain: " << name;
}

// ---------------------------------------------------------------------------
// scaledMean() — the guarded division behind every derived mean published on
// the nodestore_state gauge.
//
// The property under test is not "it divides". It is that a zero denominator
// yields absence rather than a plausible zero, because a dashboard must show
// a gap instead of a number an operator would believe. Every expected value
// below is an independently computed constant, never a restatement of the
// implementation's own expression: `EXPECT_EQ(mean, total / count)` would
// pass even if both sides were wrong the same way.
// ---------------------------------------------------------------------------

namespace {

using Registry = MetricsRegistry;

// Compile-time checks first, so a regression is a build failure. Each
// expected value is written as a literal worked out by hand.
static_assert(Registry::scaledMean(500, 4) == 125);           // 500/4 exactly
static_assert(Registry::scaledMean(9, 1) == 9);               // single sample
static_assert(Registry::scaledMean(0, 4) == 0);               // real zero mean
static_assert(Registry::scaledMean(7, 2) == 3);               // 3.5 truncates
static_assert(Registry::scaledMean(7, 5, 100) == 140);        // 1.4 scaled
static_assert(Registry::scaledMean(4, 4, 100) == 100);        // depth exactly 1
static_assert(Registry::scaledMean(1, 3, 100) == 33);         // 0.333 scaled
static_assert(!Registry::scaledMean(500, 0).has_value());     // no samples
static_assert(!Registry::scaledMean(0, 0).has_value());       // idle, not zero
static_assert(!Registry::scaledMean(500, 4, 0).has_value());  // scale 0

}  // namespace

TEST(MetricsRegistryScaledMean, zero_count_reports_absence_not_zero)
{
    // The whole point of the helper. A mean over no samples is undefined, and
    // reporting it as 0 would draw a believable flat line at the bottom of a
    // latency axis. Absence is the only honest answer.
    EXPECT_FALSE(Registry::scaledMean(500, 0).has_value());
    EXPECT_FALSE(Registry::scaledMean(0, 0).has_value());
    EXPECT_FALSE(Registry::scaledMean(std::numeric_limits<std::uint64_t>::max(), 0).has_value());

    // Cause, not just state: absence is specific to a zero denominator. The
    // same numerator with one sample does produce a value, so the guard is
    // keyed on the count and is not rejecting everything.
    ASSERT_TRUE(Registry::scaledMean(500, 1).has_value());
    EXPECT_EQ(Registry::scaledMean(500, 1), std::optional<std::int64_t>{500});
}

TEST(MetricsRegistryScaledMean, zero_total_over_real_samples_is_a_genuine_zero)
{
    // The negative counterpart of the test above, and the reason absence and
    // zero must stay distinguishable: a store fast enough that every sample
    // truncated to 0 us really does have a mean of 0. That must be reported,
    // not suppressed, or a working fast path looks like a dead one.
    auto const mean = Registry::scaledMean(0, 32);
    ASSERT_TRUE(mean.has_value());
    EXPECT_EQ(mean, std::optional<std::int64_t>{0});
}

TEST(MetricsRegistryScaledMean, exact_means_are_computed_exactly)
{
    // Independently computed expectations: 4800/32 is 150 by hand.
    EXPECT_EQ(Registry::scaledMean(4800, 32), 150);
    // A mean equal to its own total when there is one sample.
    EXPECT_EQ(Registry::scaledMean(917, 1), 917);
    // Truncation toward zero is the documented behaviour: 99/10 is 9.9.
    EXPECT_EQ(Registry::scaledMean(99, 10), 9);
}

TEST(MetricsRegistryScaledMean, scale_recovers_the_fractional_digits)
{
    // Mean writer depth is the reason `scale` exists. Unscaled, a depth of
    // 1.4 truncates to 1 and is indistinguishable from an idle 1.0; the x100
    // form must keep the fraction.
    EXPECT_EQ(Registry::scaledMean(7, 5), 1);         // the lost signal
    EXPECT_EQ(Registry::scaledMean(7, 5, 100), 140);  // the kept signal

    // A pure fraction with no whole part must survive too. Without scaling
    // the remainder this would read 0 and the metric would be useless.
    EXPECT_EQ(Registry::scaledMean(1, 4, 100), 25);
    EXPECT_EQ(Registry::scaledMean(3, 8, 100), 37);  // 0.375 truncated

    // Scaling must not invent precision where the value is already whole.
    EXPECT_EQ(Registry::scaledMean(8, 4, 100), 200);
}

TEST(MetricsRegistryScaledMean, large_inputs_saturate_instead_of_wrapping)
{
    constexpr auto kU64Max = std::numeric_limits<std::uint64_t>::max();
    constexpr auto kI64Max = std::numeric_limits<std::int64_t>::max();

    // A uint64 total that does not fit the signed gauge must clamp. Wrapping
    // would surface as a sudden dip to a healthy-looking small number, which
    // is the failure mode worth preventing.
    auto const saturated = Registry::scaledMean(kU64Max, 1);
    if (!saturated.has_value())
        FAIL() << "a saturated mean must still be reported";
    EXPECT_EQ(*saturated, kI64Max);

    // Scaling must not overflow either: this quotient times 100 exceeds
    // int64 range, so it clamps rather than wraps negative.
    auto const scaled = Registry::scaledMean(kU64Max, 2, 100);
    if (!scaled.has_value())
        FAIL() << "a saturated scaled mean must still be reported";
    EXPECT_EQ(*scaled, kI64Max);

    // Every result is non-negative; a negative latency or depth is
    // meaningless and is the visible symptom of a wrap.
    EXPECT_GE(*saturated, 0);
    EXPECT_GE(*scaled, 0);

    // Just below the boundary the value is exact, not clamped, so the clamp
    // above is a real bound and not a blanket ceiling on everything.
    auto const exact = Registry::scaledMean(static_cast<std::uint64_t>(kI64Max), 1);
    EXPECT_EQ(exact, std::optional<std::int64_t>{kI64Max});
    auto const belowBoundary = Registry::scaledMean(1'000'000, 4, 100);
    EXPECT_EQ(belowBoundary, std::optional<std::int64_t>{25'000'000});
}

TEST(MetricsRegistryScaledMean, default_scale_is_one)
{
    // The two-argument form is the latency case and must not scale silently;
    // if the default were 100 every published latency would be 100x wrong.
    // 360/8 is 45 by hand -- an independent literal, not a restatement of the
    // implementation. A default of 100 would read 4500 here.
    EXPECT_EQ(Registry::scaledMean(360, 8), 45);
}

namespace {

/**
 * Segments the producer can emit, paired with the range each denotes.
 *
 * Both shapes come from xrpl::to_string(ClosedInterval): `first-last`, and a
 * bare number when first equals last.
 */
constexpr std::array<std::pair<std::string_view, std::pair<std::uint32_t, std::uint32_t>>, 6>
    kProducibleSegments{
        {
            {"32570-50000", {32570, 50000}},
            {"50005-75891421", {50005, 75891421}},
            {"0-1", {0, 1}},
            {"5000", {5000, 5000}},
            {"0", {0, 0}},
            {"1-1", {1, 1}},
        },
};

/**
 * Segments no producer emits and the parser must refuse.
 *
 * `5-6 ` and `0x10` are the two that pin the consumed-everything check: they
 * start with digits from_chars can read, so only the `ptr != end` test rejects
 * them. from_chars refuses the other ten on its own. Keep those two.
 */
constexpr std::array<std::string_view, 12> kUnreadableSegments{
    "",
    "-",
    "-5",
    "5-",
    "abc",
    "5-a",
    "a-5",
    "5--6",
    " 5-6",
    "5-6 ",
    "+5",
    "0x10",
};

}  // namespace

TEST(MetricsRegistryParseLedgerRange, dashed_segment_yields_both_bounds)
{
    // The ordinary shape. Both bounds must survive, because the gauge publishes
    // them as separate `start` and `end` series and a dashboard subtracts them.
    EXPECT_EQ(
        Registry::parseLedgerRange("32570-50000"),
        (std::pair<std::uint32_t, std::uint32_t>{32570, 50000}));
    EXPECT_EQ(
        Registry::parseLedgerRange("50005-75891421"),
        (std::pair<std::uint32_t, std::uint32_t>{50005, 75891421}));
}

TEST(MetricsRegistryParseLedgerRange, single_ledger_segment_is_a_range_not_a_reject)
{
    // A node holding exactly one complete ledger renders as a bare number, so
    // treating a dashless segment as malformed reports nothing at all for that
    // node -- the reading an operator most needs while a node is catching up.
    auto const one = Registry::parseLedgerRange("5000");
    if (!one.has_value())
        FAIL() << "a single-ledger segment must parse";
    EXPECT_EQ(one->first, 5000u);
    EXPECT_EQ(one->second, 5000u);

    // Cause, not just state: acceptance is specific to an all-digit segment.
    // These two prove the dashless branch is not simply accepting everything,
    // so the test above would still fail if the guard were removed outright.
    EXPECT_FALSE(Registry::parseLedgerRange("abc").has_value());
    EXPECT_FALSE(Registry::parseLedgerRange("5-").has_value());
}

TEST(MetricsRegistryParseLedgerRange, every_producible_segment_parses_exactly)
{
    for (auto const& [segment, expected] : kProducibleSegments)
    {
        // Comparing the whole optional covers both "was it parsed" and "are the
        // bounds right" in one exact assertion, and keeps the loop going so one
        // bad row cannot hide the other five.
        EXPECT_EQ(Registry::parseLedgerRange(segment), std::optional{expected})
            << "segment: " << segment;
    }
}

TEST(MetricsRegistryParseLedgerRange, unreadable_segments_are_refused)
{
    for (auto const segment : kUnreadableSegments)
    {
        EXPECT_FALSE(Registry::parseLedgerRange(segment).has_value())
            << "accepted an unreadable segment: [" << segment << "]";
    }
}

TEST(MetricsRegistryParseLedgerRange, bounds_are_exact_at_the_sequence_limits)
{
    // The width comes from the function's own return type, so widening the
    // sequence cannot leave this asserting against a stale boundary.
    using Seq = decltype(Registry::parseLedgerRange("0"))::value_type::first_type;
    constexpr auto kMaxSeq = std::numeric_limits<Seq>::max();
    auto const maxText = std::to_string(kMaxSeq);

    auto const atLimit = Registry::parseLedgerRange(maxText);
    if (!atLimit.has_value())
        FAIL() << "rejected the largest representable sequence: " << maxText;
    EXPECT_EQ(atLimit->first, kMaxSeq);
    EXPECT_EQ(atLimit->second, kMaxSeq);

    // One past the limit does not wrap to a small, believable sequence.
    auto const pastLimit = std::to_string(static_cast<std::uint64_t>(kMaxSeq) + 1);
    EXPECT_FALSE(Registry::parseLedgerRange(pastLimit).has_value())
        << "overflowed instead of refusing: " << pastLimit;
}

TEST(MetricsRegistryParseLedgerRange, reads_back_what_the_real_producer_wrote)
{
    // Drives the actual producer rather than a restatement of its format, so a
    // change to to_string() fails here instead of silently changing what the
    // gauge reports. The middle interval is one ledger wide on purpose: that is
    // the shape that renders without a dash.
    xrpl::RangeSet<std::uint32_t> ledgers;
    ledgers.insert(xrpl::range<std::uint32_t>(32570, 50000));
    ledgers.insert(xrpl::range<std::uint32_t>(60000, 60000));
    ledgers.insert(xrpl::range<std::uint32_t>(70000, 75891421));

    auto const rendered = xrpl::to_string(ledgers);

    std::vector<std::pair<std::uint32_t, std::uint32_t>> recovered;
    std::string_view rest{rendered};
    while (!rest.empty())
    {
        auto const comma = rest.find(',');
        auto const segment = rest.substr(0, comma);

        auto const parsed = Registry::parseLedgerRange(segment);
        if (!parsed.has_value())
        {
            FAIL() << "producer emitted a segment the parser refuses: [" << segment << "] from "
                   << rendered;
        }
        recovered.push_back(*parsed);

        rest = (comma == std::string_view::npos) ? std::string_view{} : rest.substr(comma + 1);
    }

    std::vector<std::pair<std::uint32_t, std::uint32_t>> const expected{
        {32570, 50000},
        {60000, 60000},
        {70000, 75891421},
    };
    EXPECT_EQ(recovered, expected) << "rendered as: " << rendered;

    // Cause, not just state: every interval survived the round trip, so none
    // was dropped and no later index shifted down to fill a gap.
    EXPECT_EQ(recovered.size(), ledgers.iterative_size());
}

// ---------------------------------------------------------------------------
// 4. daysUntil() — the signed deadline arithmetic behind unl_expiry_days.
//
// The property under test is the sign, not the magnitude. NetClock's rep is
// std::uint32_t, so subtracting two of its time_points in the clock's own
// duration wraps as soon as the deadline is in the past: a list that expired
// yesterday reports about +49,709 days, which reads as the healthiest possible
// value on a panel whose thresholds colour high numbers green. Every case
// below therefore pins an exact value on the far side of the deadline, plus
// the "never expires" sentinel, which must stay above every finite reading.
//
// Each expected value is a hand-worked literal with an exact binary
// representation, so EXPECT_EQ on a double is sound here and no case restates
// the implementation's own expression.
// ---------------------------------------------------------------------------

namespace {

/**
 * Build a NetClock time_point from a count of seconds since the XRPL epoch.
 */
constexpr xrpl::NetClock::time_point
netTime(std::uint32_t seconds)
{
    return xrpl::NetClock::time_point{xrpl::NetClock::duration{seconds}};
}

// An arbitrary "now", far enough from both ends of uint32_t that a case may
// move the deadline either side of it.
constexpr auto kNow = netTime(800'000'000);

constexpr auto kDay = 86'400U;

// Ahead of the deadline: ordinary positive readings.
static_assert(Registry::daysUntil(netTime(800'000'000 + (7 * kDay)), kNow) == 7.0);
static_assert(Registry::daysUntil(netTime(800'000'000 + (kDay / 2)), kNow) == 0.5);
static_assert(Registry::daysUntil(kNow, kNow) == 0.0);

// Past the deadline: the readings the unsigned subtraction used to wrap.
static_assert(Registry::daysUntil(netTime(800'000'000 - kDay), kNow) == -1.0);
static_assert(Registry::daysUntil(netTime(800'000'000 - (kDay / 2)), kNow) == -0.5);
static_assert(Registry::daysUntil(netTime(800'000'000 - (30 * kDay)), kNow) == -30.0);

// The sentinel the config path sets for a list that never expires.
static_assert(
    Registry::daysUntil(xrpl::NetClock::time_point::max(), kNow) ==
    std::numeric_limits<double>::infinity());

}  // namespace

TEST(MetricsRegistryDaysUntil, a_passed_deadline_reads_negative_not_wrapped)
{
    // The defect this helper exists for. Subtracting in NetClock's own
    // unsigned duration turns "expired a day ago" into "+49,709 days left",
    // so a threshold watching for a small number never trips.
    EXPECT_EQ(Registry::daysUntil(netTime(800'000'000 - kDay), kNow), -1.0);
    EXPECT_LT(Registry::daysUntil(netTime(800'000'000 - kDay), kNow), 0.0);

    // One second past the deadline is already negative, so the sign flips at
    // the deadline rather than somewhere inside the first day.
    EXPECT_LT(Registry::daysUntil(netTime(800'000'000 - 1), kNow), 0.0);
    EXPECT_EQ(Registry::daysUntil(kNow, kNow), 0.0);
}

TEST(MetricsRegistryDaysUntil, readings_decrease_monotonically_as_the_deadline_passes)
{
    // Walks the deadline from a week out to a week gone in hour steps and
    // requires every reading to be strictly below the one before it. A wrap
    // anywhere in that walk is a jump upward, so this fails on the exact
    // second the old arithmetic went wrong rather than only on sampled points.
    constexpr auto kHour = 3'600U;
    auto previous = Registry::daysUntil(netTime(800'000'000 + (7 * kDay)), kNow);

    for (std::uint32_t offset = (7 * kDay) - kHour; offset > 0; offset -= kHour)
    {
        auto const ahead = Registry::daysUntil(netTime(800'000'000 + offset), kNow);
        EXPECT_LT(ahead, previous) << "ahead of deadline by " << offset << "s";
        previous = ahead;
    }

    for (std::uint32_t offset = 0; offset <= 7 * kDay; offset += kHour)
    {
        auto const behind = Registry::daysUntil(netTime(800'000'000 - offset), kNow);
        EXPECT_LT(behind, previous) << "past deadline by " << offset << "s";
        previous = behind;
    }

    // Ends a full week past the deadline, which is where the wrap was largest.
    EXPECT_EQ(Registry::daysUntil(netTime(800'000'000 - (7 * kDay)), kNow), -7.0);
}

TEST(MetricsRegistryDaysUntil, never_expires_sentinel_outranks_every_finite_reading)
{
    // A list loaded from the config file carries time_point::max() rather than
    // a date. Reported as a number it would be about 40,000 days, which is
    // indistinguishable from the wrap above; infinity says "no deadline" and
    // cannot be mistaken for a count of days.
    auto const never = Registry::daysUntil(xrpl::NetClock::time_point::max(), kNow);

    EXPECT_EQ(never, std::numeric_limits<double>::infinity());
    EXPECT_GT(never, Registry::daysUntil(netTime(4'000'000'000U), kNow));

    // The reason the value matters: every "expiring soon" comparison must be
    // false for it, and every "already expired" comparison too.
    EXPECT_FALSE(never < 0.0);
    EXPECT_FALSE(never < std::numeric_limits<double>::max());
}

TEST(MetricsRegistryDaysUntil, the_sentinel_is_the_one_the_validator_list_sets)
{
    // Pins the sentinel to the type's own maximum rather than to a literal, so
    // a change to NetClock's width cannot leave this test agreeing with a
    // value the config path no longer produces.
    constexpr auto kMaxSeconds = std::numeric_limits<xrpl::NetClock::rep>::max();

    EXPECT_EQ(xrpl::NetClock::time_point::max().time_since_epoch().count(), kMaxSeconds);
    EXPECT_EQ(
        Registry::daysUntil(netTime(kMaxSeconds), kNow), std::numeric_limits<double>::infinity());

    // One second below the sentinel is a real date, so it reports a number of
    // days rather than the sentinel. Without this the sentinel branch could be
    // swallowing a whole range of legitimate deadlines.
    EXPECT_LT(
        Registry::daysUntil(netTime(kMaxSeconds - 1), kNow),
        std::numeric_limits<double>::infinity());
}

// ---------------------------------------------------------------------------
// 5. The registry lifecycle.
//
// The core is compiled into xrpl.libxrpl, which this binary links in both
// builds, so every test below runs in both. The headers here serve only this
// group, and two of them name types that exist in one build only, so they sit
// beside their uses rather than at the top of the file.
// ---------------------------------------------------------------------------

#include <xrpl/beast/utility/Journal.h>

#ifdef XRPL_ENABLE_TELEMETRY
#include <xrpl/basics/base_uint.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobTypes.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/telemetry/ValidationTracker.h>

#include <helpers/CollectedCounters.h>
#include <helpers/ManualMetricReader.h>
#include <opentelemetry/sdk/metrics/data/metric_data.h>
#include <opentelemetry/sdk/metrics/export/metric_producer.h>
#include <opentelemetry/sdk/metrics/instruments.h>

#include <functional>
#include <map>
#include <memory>
#include <span>
#endif

namespace {

/**
 * OTLP/HTTP endpoint every registry below is given.
 *
 * Port 1 has no listener, so every export attempt gets an immediate connection
 * refusal. The reader collects once when it starts and then every 10 s. A
 * routable-but-dead address would leave each export waiting for the
 * exporter's request timeout, and stop() joins the reader thread, so the test
 * would wait with it.
 */
constexpr std::string_view kTestEndpoint{"http://127.0.0.1:1/v1/metrics"};

/**
 * Resource identity stamped on the test pipeline. Fixed values, so any
 * difference a test sees between two registries comes from the objects and not
 * from their config.
 */
constexpr std::string_view kTestServiceName{"metrics-registry-test-service"};
constexpr std::string_view kTestServiceVersion{"0.0.0-test"};
constexpr std::string_view kTestInstanceId{"metrics-registry-test-instance"};
constexpr std::string_view kTestNodeId{"metrics-registry-test-node"};

/**
 * Options for every registry below.
 *
 * A function rather than a namespace-scope constant: the fields are
 * std::string, so a constant would need dynamic initialisation to run before
 * the first test.
 *
 * Default-constructed and then assigned, the shape makeMetricsRegistryOptions()
 * in Application.cpp uses to build this same struct. Default construction
 * leaves no member indeterminate: every std::string is empty, networkId is 0
 * and useTls is false. A designated-initializer list naming a subset would trip
 * -Wmissing-designated-field-initializers, an error in this build, and would
 * trip it again the next time a field is added to Options.
 *
 * networkId stays 0 and useTls false, so the three TLS paths stay empty: the
 * exporter reads them only over TLS. No test asserts on a resource attribute.
 */
MetricsRegistry::Options
testOptions()
{
    MetricsRegistry::Options options;
    options.endpoint = std::string{kTestEndpoint};
    options.serviceName = std::string{kTestServiceName};
    options.serviceVersion = std::string{kTestServiceVersion};
    options.serviceInstanceId = std::string{kTestInstanceId};
    options.nodeId = std::string{kTestNodeId};
    return options;
}

/**
 * Call every record and increment method on @p registry once.
 *
 * All twelve are driven from one place, so a method added to the class
 * without a line here reads as an uncovered method rather than as a passing
 * test.
 *
 * @param registry  The registry to drive.
 * @param tag       Folded into every attribute value, so one call's label sets
 *                  are disjoint from another call's. A tag unused before
 *                  stop() is what makes each set first-seen afterwards.
 */
void
recordEverything(MetricsRegistry& registry, std::string const& tag)
{
    registry.recordRpcStarted("started_" + tag);
    registry.recordRpcFinished("finished_" + tag, 1000);
    registry.recordRpcErrored("errored_" + tag, 500);
    registry.recordJobQueued("queued_" + tag, "ProcessLData");
    registry.recordJobStarted("started_" + tag, "RcvGetLedger", 200);
    registry.recordJobFinished("finished_" + tag, "RcvGetObjByHash", 3000);
    registry.incrementLedgersClosed();
    registry.incrementValidationsSent();
    registry.incrementValidationsChecked();
    registry.incrementLedgerHistoryMismatch("mismatch_" + tag);
    registry.incrementTxqExpired();
    registry.incrementTxqDropped("dropped_" + tag);
}

/**
 * Fixture for the lifecycle tests.
 *
 * Holds the journal only. Each test builds its own registry: the class is
 * neither copyable nor movable, and each test needs its own enable flag or its
 * own stop ordering.
 */
class MetricsRegistryTest : public ::testing::Test
{
protected:
    beast::Journal j_{beast::Journal::getNullSink()};
};

}  // namespace

// ---------------------------------------------------------------------------
// The disabled path. enabled=false makes every method inert in both builds, so
// every assertion here holds unguarded.
// ---------------------------------------------------------------------------

TEST_F(MetricsRegistryTest, disabled_construction)
{
    MetricsRegistry const registry(false, j_, testOptions());

    EXPECT_EQ(registry.isEnabled(), false);

    // Mutation: drop the `enabled_ &&` term from recording(). A disabled
    // registry would report itself recordable, and every call site would walk
    // into an instrument that was never created.
    EXPECT_EQ(registry.recording(), false);

    // Mutation: delete `if (!enabled_) return;` from the constructor. A node
    // with telemetry off would open an OTLP exporter and start a reader
    // thread. In a telemetry-off build the same value comes from the #else
    // branch of hasPipeline().
    EXPECT_EQ(registry.hasPipeline(), false);
}

TEST_F(MetricsRegistryTest, disabled_construct_stop)
{
    MetricsRegistry registry(false, j_, testOptions());

    registry.stop();
    registry.stop();

    // Mutation, telemetry-on build: delete `if (!provider_) return;` from
    // stop(). provider_ is null on this path because the constructor returned
    // before building it, so the first call would dereference an empty
    // shared_ptr. With telemetry off stop() has no body to break, and the three
    // values below are what that build pins.
    EXPECT_EQ(registry.isEnabled(), false);
    EXPECT_EQ(registry.recording(), false);
    EXPECT_EQ(registry.hasPipeline(), false);
}

TEST_F(MetricsRegistryTest, disabled_recording_methods)
{
    MetricsRegistry registry(false, j_, testOptions());

    // A crash canary rather than a guard with a single-line mutation: both the
    // recording() test and the null-instrument test would have to go before a
    // record method faulted here. It is the line a sanitizer build turns into
    // real coverage.
    EXPECT_NO_THROW(recordEverything(registry, "disabled"));

    // State after the sweep. enabled_ is `bool const`, so no mutation can turn
    // the first two lines red on this path; hasPipeline() is the one that can --
    // a record path that assigned provider_ would fail it.
    EXPECT_EQ(registry.isEnabled(), false);
    EXPECT_EQ(registry.recording(), false);
    EXPECT_EQ(registry.hasPipeline(), false);

    registry.stop();
    EXPECT_EQ(registry.isEnabled(), false);
    EXPECT_EQ(registry.recording(), false);
}

// ---------------------------------------------------------------------------
// The enabled path. In a telemetry-on build these drive a real OTLP exporter,
// MeterProvider and set of instruments; in a telemetry-off build they drive the
// stubs, where recording() is just the enable flag and no pipeline exists.
// ---------------------------------------------------------------------------

TEST_F(MetricsRegistryTest, enabled_registry_records_from_construction)
{
    // The registry is usable the moment it exists, which is why Application
    // can declare it ahead of every subsystem that records. Nothing stops it
    // here either, so the scope exit also covers the enabled destructor path.
    // const because every method this test calls is const.
    MetricsRegistry const registry(true, j_, testOptions());

    // Mutation: isEnabled() returning a literal false. The disabled test
    // asserts the opposite value, so only the enabled tests catch this. Not
    // "drop the enabled_(enabled) member init" -- enabled_ is `bool const` with
    // no default, so a constructor omitting it does not compile.
    EXPECT_EQ(registry.isEnabled(), true);

    // Mutation: seed phase_ with Phase::Stopped instead of Phase::Ready.
    // Nothing in the class ever stores Ready, so the node would stay silent
    // for its whole run. Also catches recording() testing phase_ == Stopped.
    EXPECT_EQ(registry.recording(), true);

#ifdef XRPL_ENABLE_TELEMETRY
    // Telemetry-on only, and the property this refactoring exists to test: the
    // constructor builds the pipeline, so no later start() call has to.
    // Mutation: delete the initExporterAndProvider(options) call from the
    // constructor's try block.
    EXPECT_EQ(registry.hasPipeline(), true);
#else
    // Telemetry-off: the pipeline compiles out, so hasPipeline() is a literal
    // false. Mutation: return true from that #else branch, which would tell a
    // caller it may register an observable that can never export.
    EXPECT_EQ(registry.hasPipeline(), false);
#endif
}

TEST_F(MetricsRegistryTest, every_record_method_runs_while_recording)
{
    MetricsRegistry registry(true, j_, testOptions());
    ASSERT_EQ(registry.recording(), true);

    // The one test that drives all twelve real entry points against a real
    // SDK provider. No point can be read back -- the core owns its provider and
    // exposes no reader -- so the sweep is a crash canary and the assertions
    // below are the deterministic part.
    EXPECT_NO_THROW(recordEverything(registry, "live"));

    // Mutation: a record method that stores Phase::Stopped or resets provider_
    // as a side effect. Either would silence the node after its first metric.
    EXPECT_EQ(registry.isEnabled(), true);
    EXPECT_EQ(registry.recording(), true);
#ifdef XRPL_ENABLE_TELEMETRY
    EXPECT_EQ(registry.hasPipeline(), true);
#endif
}

TEST_F(MetricsRegistryTest, stop_closes_the_gate_and_leaves_enabled_true)
{
    MetricsRegistry registry(true, j_, testOptions());

    // Setup: the gate really is open, so a false reading below is attributable
    // to stop() and not to construction.
    ASSERT_EQ(registry.recording(), true);

    registry.stop();

    // isEnabled() reports what config asked for; recording() reports whether a
    // record call is safe. The value of this line is the PAIR it forms with the
    // recording() assertion below -- true beside false -- which is what shows
    // the gate is a phase and not the enable flag.
    //
    // Named honestly, because no single-line change makes this line fail in
    // BOTH builds. enabled_ is `bool const`, so clearing it in stop() does not
    // compile -- the type already forbids the defect. Rewriting isEnabled() as
    // recording() is red only where stop() can move the phase, which is the
    // telemetry-on build.
    EXPECT_EQ(registry.isEnabled(), true);

#ifdef XRPL_ENABLE_TELEMETRY
    // Mutation: delete the phase_.store(Phase::Stopped, release) line from
    // stop(). Every XRPL_METRIC_* call site reads recording() before it
    // touches an instrument, so that one store is the whole gate.
    EXPECT_EQ(registry.recording(), false);

    // A separate observation from the gate, because a separate line does it:
    // one stores the phase, another drops the provider. Mutation: delete
    // provider_.reset() from stop().
    EXPECT_EQ(registry.hasPipeline(), false);
#else
    // Telemetry-off: stop()'s body is entirely inside the guard, so it cannot
    // move phase_, and recording() is the enable flag here. Pinned so that an
    // #else branch which started gating shows up as a change.
    EXPECT_EQ(registry.recording(), true);
#endif
}

TEST_F(MetricsRegistryTest, records_after_stop_are_inert)
{
    MetricsRegistry registry(true, j_, testOptions());

    // Label sets that already have SDK storage by the time stop() runs.
    recordEverything(registry, "before_stop");

    registry.stop();

#ifdef XRPL_ENABLE_TELEMETRY
    ASSERT_EQ(registry.recording(), false);
#endif

    // The same twelve methods with a tag never used before stop(), so every
    // attribute set here is first-seen -- including four histogram records
    // across three instruments, which is the case that allocates through the
    // AggregationConfig the destroyed View owned.
    //
    // Mutation: delete the `!recording()` test from any record method. That is
    // the regression this file exists for, and it is reliably red only under a
    // sanitizer: with none, a read of freed memory can still return and pass.
    EXPECT_NO_THROW(recordEverything(registry, "after_stop"));

    // Deterministic part: no record path reopens the gate or rebuilds the
    // pipeline.
    EXPECT_EQ(registry.isEnabled(), true);
#ifdef XRPL_ENABLE_TELEMETRY
    EXPECT_EQ(registry.recording(), false);
    EXPECT_EQ(registry.hasPipeline(), false);
#endif
}

TEST_F(MetricsRegistryTest, stop_twice_is_safe)
{
    MetricsRegistry registry(true, j_, testOptions());

    registry.stop();

    // run() and the Application destructor both call stop(), so a second call
    // is the ordinary shutdown path. Mutation: delete `if (!provider_) return;`
    // from stop(). provider_ is null by now, so this call would dereference an
    // empty shared_ptr on every clean shutdown. The registry's own destructor
    // then makes a third call.
    EXPECT_NO_THROW(registry.stop());

    EXPECT_EQ(registry.isEnabled(), true);
#ifdef XRPL_ENABLE_TELEMETRY
    EXPECT_EQ(registry.recording(), false);
    EXPECT_EQ(registry.hasPipeline(), false);
#endif
}

// ---------------------------------------------------------------------------
// Class-surface assertions. These read what the class declares, not what a
// registry does, so the compiler decides them and the test reports the answer.
// ---------------------------------------------------------------------------

// The `state_changes_total` counter has no registry-owned wrapper method by
// design: it is emitted from a labelled call-site macro in
// NetworkOPsImp::setMode, which is the only place that knows {from,to}. Adding
// incrementStateChanges() would put an unlabelled instrument beside the
// labelled one, so Prometheus would carry two conflicting versions of one
// metric name.
TEST_F(MetricsRegistryTest, state_changes_counter_has_no_registry_wrapper)
{
    auto const hasIncrementStateChanges = []<typename T>(T* r) {
        return requires { r->incrementStateChanges(); };
    };
    EXPECT_FALSE(hasIncrementStateChanges(static_cast<MetricsRegistry*>(nullptr)));

    // Positive control: a sibling parity counter that is a registry wrapper is
    // still detectable, so the trait above is really probing for the method and
    // not vacuously false.
    auto const hasIncrementLedgersClosed = []<typename T>(T* r) {
        return requires { r->incrementLedgersClosed(); };
    };
    EXPECT_TRUE(hasIncrementLedgersClosed(static_cast<MetricsRegistry*>(nullptr)));
}

#ifndef XRPL_ENABLE_TELEMETRY

// meter() is the only accessor that reaches the OTel SDK, and in a
// telemetry-off build it is not a member at all. The check is red if the
// accessor escapes its #ifdef and drags the SDK into this build.
TEST_F(MetricsRegistryTest, telemetry_off_build_exposes_no_meter_accessor)
{
    auto const hasMeter = []<typename T>(T* r) { return requires { r->meter(); }; };
    EXPECT_FALSE(hasMeter(static_cast<MetricsRegistry*>(nullptr)));

    // Positive control: recording() -- an accessor that exists in both builds
    // -- is detectable on the same trait shape.
    auto const hasRecording = []<typename T>(T* r) { return requires { r->recording(); }; };
    EXPECT_TRUE(hasRecording(static_cast<MetricsRegistry*>(nullptr)));
}

#endif  // !XRPL_ENABLE_TELEMETRY

#ifdef XRPL_ENABLE_TELEMETRY

// ---------------------------------------------------------------------------
// getValidationTracker() is declared in a telemetry-on build only, because only
// the observable-gauge callbacks drain the tracker. Two production call sites
// reach it this way, so the accessor has to hand back the live member.
// ---------------------------------------------------------------------------

TEST_F(MetricsRegistryTest, validation_tracker_is_owned_per_registry)
{
    MetricsRegistry first(true, j_, testOptions());
    MetricsRegistry second(true, j_, testOptions());

    // Setup: both trackers start empty, so a count below is attributable to
    // the record call and not to fixture state.
    ASSERT_EQ(first.getValidationTracker().totalValidationsSent(), 0u);
    ASSERT_EQ(second.getValidationTracker().totalValidationsSent(), 0u);

    first.getValidationTracker().recordOurValidation(
        xrpl::uint256{std::uint64_t{7}}, xrpl::LedgerIndex{7});

    // Exact counts on both sides: the reference is live, so the write lands,
    // and it lands on one registry only.
    //
    // Mutation: return a reference to a function-local static from
    // getValidationTracker(). One shared tracker would put this count on
    // `second` as well, so two registries in one process would report one
    // merged agreement figure.
    EXPECT_EQ(first.getValidationTracker().totalValidationsSent(), 1u);
    EXPECT_EQ(second.getValidationTracker().totalValidationsSent(), 0u);
}

// ---------------------------------------------------------------------------
// 6. The zero start.
//
// A Prometheus series born by an event cannot show that event: increase()
// needs an earlier sample to count from. The constructor therefore puts every
// parity counter it creates at 0 for each label value, and jobq_stall_total at
// 0 for each job type the job queue can run. These tests hand in a reader
// through Options::extraReader and read those points back.
//
// Instrument names and the `reason` and `job_type` keys are written out,
// because they are what the dashboards query: a rename should fail here. The
// label values come from the constants the callers pass and from JobTypes,
// never from a copy of their spelling.
// ---------------------------------------------------------------------------

namespace {

using xrpl::test::addCounterPoint;
using xrpl::test::collectCounters;
using xrpl::test::CollectedCounter;
using xrpl::test::CounterLabels;
using xrpl::test::ManualMetricReader;

/**
 * The label key the dashboards filter the reason counters on.
 */
constexpr std::string_view kReasonKey{"reason"};

/**
 * The label key jobq_stall_total is split by.
 */
constexpr std::string_view kJobTypeKey{"job_type"};

/**
 * The stall counter's instrument name.
 */
constexpr std::string_view kJobStallCounter{"jobq_stall_total"};

/**
 * Count one closed ledger the way RCLConsensus does.
 *
 * RCLConsensus counts through XRPL_METRIC_COUNTER_INC, which creates its own
 * instrument from the shared name and description on the registry's meter.
 * This creates one the same way, so a test sees whether it lands on the
 * series the registry started. It does not call the macro: the macro keeps
 * its instrument in a function-local static, which would outlive this test's
 * registry.
 *
 * @param registry The registry whose meter the instrument is created on.
 */
void
recordLedgerClosed(MetricsRegistry& registry)
{
    registry.meter()
        ->CreateUInt64Counter(
            xrpl::telemetry::kLedgersClosedTotal, xrpl::telemetry::kLedgersClosedTotalDesc)
        ->Add(1);
}

/**
 * A parity counter with no labels.
 *
 * @note A plain aggregate. The table below is constexpr, so any thread may
 * read it.
 */
struct UnlabelledCounter
{
    /**
     * Instrument name.
     */
    std::string_view name;

    /**
     * Records one event the way production does.
     */
    void (*record)(MetricsRegistry&) = nullptr;
};

/**
 * A parity counter labelled by `reason`.
 *
 * @note A plain aggregate. The table below is constexpr, so any thread may
 * read it.
 */
struct ReasonCounter
{
    /**
     * Instrument name.
     */
    std::string_view name;

    /**
     * The registry method that counts one event for a reason.
     */
    void (MetricsRegistry::*increment)(std::string_view) = nullptr;

    /**
     * Every reason the callers record: the constants they pass.
     */
    std::span<std::string_view const> reasons;
};

/**
 * The unlabelled parity counters the constructor creates.
 */
constexpr std::array kUnlabelledCounters{
    UnlabelledCounter{.name = "ledgers_closed_total", .record = recordLedgerClosed},
    UnlabelledCounter{
        .name = "validations_sent_total",
        .record = [](MetricsRegistry& registry) { registry.incrementValidationsSent(); },
    },
    UnlabelledCounter{
        .name = "validations_checked_total",
        .record = [](MetricsRegistry& registry) { registry.incrementValidationsChecked(); },
    },
    UnlabelledCounter{
        .name = "txq_expired_total",
        .record = [](MetricsRegistry& registry) { registry.incrementTxqExpired(); },
    },
};

/**
 * The parity counters labelled by `reason` that the constructor creates.
 */
constexpr std::array kReasonCounters{
    ReasonCounter{
        .name = "ledger_hash_mismatch_total",
        .increment = &MetricsRegistry::incrementLedgerHistoryMismatch,
        .reasons = xrpl::telemetry::ledger_mismatch_reason::all,
    },
    ReasonCounter{
        .name = "txq_dropped_total",
        .increment = &MetricsRegistry::incrementTxqDropped,
        .reasons = xrpl::telemetry::txq_drop_reason::all,
    },
};

/**
 * True when @p values holds no value twice.
 *
 * A value listed twice in an `all` list usually means another was left out.
 * The tests below cannot see that, because they read the same list.
 *
 * @param values A copy of one `all` list.
 * @return Whether every entry is distinct.
 */
template <std::size_t N>
consteval bool
allDistinct(std::array<std::string_view, N> values)
{
    std::ranges::sort(values);
    return std::ranges::adjacent_find(values) == values.end();
}

static_assert(allDistinct(xrpl::telemetry::ledger_mismatch_reason::all));
static_assert(allDistinct(xrpl::telemetry::txq_drop_reason::all));

/**
 * The labels of one point on a reason counter.
 *
 * @param reason The label value.
 * @return The one-label set {reason = @p reason}.
 */
CounterLabels
reasonLabels(std::string_view reason)
{
    return {{std::string{kReasonKey}, std::string{reason}}};
}

/**
 * The labels of one point on jobq_stall_total.
 *
 * @param jobType A JobTypes name.
 * @return The one-label set {job_type = @p jobType}.
 */
CounterLabels
jobTypeLabels(std::string_view jobType)
{
    return {{std::string{kJobTypeKey}, std::string{jobType}}};
}

/**
 * What one collection must show before any event: each counter in the two
 * tables, and jobq_stall_total, on one stream at 0 for each label value, and
 * no other instrument.
 *
 * jobq_stall_total has a point for each job type the job queue can run. A
 * special() type has a limit of 0, so the queue never runs it and it gets no
 * point.
 *
 * @return The expected counters, by instrument name.
 */
std::map<std::string, CollectedCounter>
expectedAtZero()
{
    std::map<std::string, CollectedCounter> expected;
    for (auto const& counter : kUnlabelledCounters)
    {
        expected[std::string{counter.name}] =
            CollectedCounter{.streams = 1, .points = {{CounterLabels{}, 0}}};
    }

    for (auto const& counter : kReasonCounters)
    {
        auto& entry = expected[std::string{counter.name}];
        entry.streams = 1;
        for (auto const reason : counter.reasons)
            entry.points[reasonLabels(reason)] = 0;
    }

    auto& stalls = expected[std::string{kJobStallCounter}];
    stalls.streams = 1;
    for (auto const& [_, info] : xrpl::JobTypes::instance())
    {
        if (!info.special())
            stalls.points[jobTypeLabels(info.name())] = 0;
    }
    return expected;
}

/**
 * Run one collection through @p reader and gather the one counter @p name.
 *
 * collectCounters() fails the running test for any point that is not an
 * integer sum, and recordJobFinished() also records the job_running_us
 * histogram. A test that finishes a job therefore reads its counter by name,
 * through the addCounterPoint() that collectCounters() uses.
 *
 * @param reader A reader attached to a live pipeline.
 * @param name   The counter's instrument name.
 * @return That counter as the collection saw it; no streams and no points if
 *         it exported nothing.
 */
CollectedCounter
collectOneCounter(ManualMetricReader& reader, std::string_view name)
{
    std::string const text{name};
    CollectedCounter counter;
    bool const collected =
        reader.Collect([&counter, &text](opentelemetry::sdk::metrics::ResourceMetrics& data) {
            for (auto const& scope : data.scope_metric_data_)
            {
                for (auto const& metric : scope.metric_data_)
                {
                    if (metric.instrument_descriptor.name_ != text)
                        continue;
                    ++counter.streams;
                    for (auto const& point : metric.point_data_attr_)
                        addCounterPoint(counter, text, point);
                }
            }
            return true;
        });
    EXPECT_TRUE(collected) << "the reader is not attached to a live pipeline";
    return counter;
}

/**
 * testOptions() with @p reader attached as the extra reader.
 *
 * @param reader The reader the test collects through.
 * @return Options for a registry the test can read back.
 */
MetricsRegistry::Options
optionsWithReader(std::shared_ptr<ManualMetricReader> reader)
{
    auto options = testOptions();
    options.extraReader = std::move(reader);
    return options;
}

/**
 * Fixture for the zero-start tests: an enabled registry built with a reader
 * the test collects through.
 *
 * The reader is attached before the constructor creates any instrument, so it
 * sees each point the constructor records.
 *
 * @code
 * // Primary use: read back what the constructor recorded.
 * auto const counters = collectCounters(*reader_);
 *
 * // Edge case: stop() destroys the pipeline the reader reads from, so no
 * // collection may follow it.
 * registry_.stop();
 * @endcode
 *
 * @note Not thread-safe: a test uses registry_ and reader_ from the gtest
 * thread only. The registry's own OTLP reader collects on its own thread,
 * and the SDK serialises those collections with reader_'s.
 */
class MetricsRegistryZeroStart : public MetricsRegistryTest
{
protected:
    /**
     * Collects on demand, on the test thread.
     */
    std::shared_ptr<ManualMetricReader> reader_ = std::make_shared<ManualMetricReader>();

    /**
     * The registry under test. Declared after reader_, so it is built after
     * it and destroyed before it.
     */
    MetricsRegistry registry_{true, j_, optionsWithReader(reader_)};
};

}  // namespace

TEST_F(MetricsRegistryZeroStart, parity_counters_export_zero_before_any_event)
{
    // Setup: the pipeline exists, so a missing point below is the zero start's
    // doing and not the fixture's.
    ASSERT_EQ(registry_.hasPipeline(), true);

    // One comparison pins it all: each parity counter the constructor creates
    // is present, on one stream, at 0 for every value its callers pass, and so
    // is jobq_stall_total for every job type the queue can run. No other
    // instrument has a point: the rpc counters and the other job counters are
    // absent because they are not started.
    //
    // Mutation: delete the Add(0) calls from initSyncInstruments(). No
    // instrument then has a point, so the collection comes back empty.
    // Mutation: drop the special() filter from the jobq_stall_total zeros. The
    // collection then has a point for each job type the queue never runs.
    EXPECT_EQ(collectCounters(*reader_), expectedAtZero());
}

TEST_F(MetricsRegistryZeroStart, each_event_reads_one_on_its_started_series)
{
    auto expected = expectedAtZero();

    // Setup: the zeros are there first, so each event below lands on a series
    // that already exists instead of creating one.
    ASSERT_EQ(collectCounters(*reader_), expected);

    for (auto const& counter : kUnlabelledCounters)
    {
        counter.record(registry_);
        expected[std::string{counter.name}].points[CounterLabels{}] = 1;
    }
    auto const afterUnlabelled = collectCounters(*reader_);
    EXPECT_EQ(afterUnlabelled, expected) << "after one event on each unlabelled counter";

    // The ledgers-closed event came through an instrument of its own, made
    // from the shared constants the way RCLConsensus makes it. One stream
    // reading 1 shows that instrument shares the series the registry started.
    //
    // Mutation: create the registry's counter with a description other than
    // kLedgersClosedTotalDesc. The event then lands on a second stream.
    ASSERT_TRUE(afterUnlabelled.contains("ledgers_closed_total"));
    auto const& ledgersClosed = afterUnlabelled.at("ledgers_closed_total");
    EXPECT_EQ(ledgersClosed.streams, 1u);
    EXPECT_EQ(ledgersClosed.points, (std::map<CounterLabels, std::int64_t>{{CounterLabels{}, 1}}));

    // One reason at a time, so each step shows that reason's series move to 1
    // while the reasons not yet recorded stay at 0.
    //
    // Mutation: build a different label set in the increment path than in the
    // startup path. The event then adds a second point instead of moving the
    // first. Starting the counter through a second instrument with its own
    // description shows up as streams == 2 instead.
    for (auto const& counter : kReasonCounters)
    {
        for (auto const reason : counter.reasons)
        {
            std::invoke(counter.increment, registry_, reason);
            expected[std::string{counter.name}].points[reasonLabels(reason)] = 1;
            EXPECT_EQ(collectCounters(*reader_), expected)
                << counter.name << " after one event for " << reason;
        }
    }
}

TEST_F(MetricsRegistryZeroStart, a_stall_at_the_threshold_lands_on_its_zero_series)
{
    auto expected = expectedAtZero().at(std::string{kJobStallCounter});

    // Setup: the job type's series is there at 0 before the stall.
    ASSERT_EQ(collectOneCounter(*reader_, kJobStallCounter), expected);

    // A job whose run time equals the threshold is a stall.
    std::string_view const jobType = xrpl::JobTypes::name(xrpl::JtPack);
    registry_.recordJobFinished(jobType, "h", xrpl::telemetry::kJobStallThresholdUs);
    // at(), so the test fails if JtPack had no zero series to move.
    expected.points.at(jobTypeLabels(jobType)) = 1;

    // The stall moves its own zero series to 1, the other job types stay at
    // 0, and the one stream the zeros started carries it all.
    //
    // Mutation: label the stall differently from its zero, for example with
    // another key in recordJobFinished() only. The stall then adds a point of
    // its own and the JtPack series stays at 0.
    // Mutation: compare with > instead of >=. The stall is then not counted.
    EXPECT_EQ(collectOneCounter(*reader_, kJobStallCounter), expected);
}

TEST_F(MetricsRegistryZeroStart, a_job_just_under_the_threshold_is_not_a_stall)
{
    auto const expected = expectedAtZero().at(std::string{kJobStallCounter});

    registry_.recordJobFinished(
        xrpl::JobTypes::name(xrpl::JtPack), "h", xrpl::telemetry::kJobStallThresholdUs - 1);

    // Mutation: drop the threshold check, so every finished job counts as a
    // stall. The JtPack series then reads 1.
    EXPECT_EQ(collectOneCounter(*reader_, kJobStallCounter), expected);
}

#endif  // XRPL_ENABLE_TELEMETRY
