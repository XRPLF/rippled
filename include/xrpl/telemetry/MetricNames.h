#pragma once

/**
 * Compile-time OTel metric name constants for the sync-diagnostics signals.
 *
 *  The metric-side counterpart of the `*SpanNames.h` headers: one constant per
 *  emitted string, so a rename is one edit and a typo is a compile error rather
 *  than a metric that silently never appears. Each instrument name, label key
 *  and bounded label value these signals define is declared here exactly
 *  once. The emit sites, the gauge registration in AppMetricGauges.cpp and
 *  the startup pre-registration use these constants. MetricsRegistry.cpp uses
 *  them for the counters and histogram views it registers for these signals.
 *  There are three exceptions. AppMetricGauges.cpp writes the `nodestore_state`
 *  sub-series names as literals. MetricsRegistry.cpp keeps the
 *  `consensus_round_duration_ms` view name in a local constant.
 *  `MetricsRegistry::addWithReason()` also writes the `reason` label key as a
 *  literal for `ledger_hash_mismatch_total`, although `label::reason` is
 *  declared here. The description of each pre-registered counter is declared
 *  here too. Its recording site and the pre-registration must pass the same
 *  text.
 *
 *  Layer map -- who references these constants:
 *
 * @code
 * +---------------------------------------------------------------------------+
 * |                   MetricNames.h  (this file, L1-metrics)                  |
 * |          namespace metric, *Desc, namespace label, namespace lval         |
 * +---------------------------------------------------------------------------+
 *         ^                 ^                   ^                    ^
 *         |                 |                   |                    |
 * +--------------+ +-----------------+ +-----------------+ +------------------+
 * | emit sites   | | AppMetricGauges | | MetricsRegistry | | unit test        |
 * | XRPL_METRIC_ | | Create*Gauge +  | | counters and    | | tests/libxrpl/   |
 * | macros under | | AddCallback     | | histogram       | | telemetry/       |
 * | src/xrpld/   | | observe(...)    | | views           | | MetricMacros.cpp |
 * +--------------+ +-----------------+ +-----------------+ +------------------+
 *         ^
 *         |  same name, description and label values
 * +------------------------------------------+
 * | startup pre-registration                 |
 * | xrpld/telemetry/                         |
 * |   MacroCounterPreRegistration.h          |
 * +------------------------------------------+
 * @endcode
 *
 *  Layers that CANNOT reference a C++ constant -- the collector config, the
 *  dashboard PromQL, `expected_metrics.json` and the runbook -- are held to
 *  these same strings by `.github/scripts/otel-naming/check_otel_naming.py`
 *  instead.
 *
 *  Where this is documented:
 *  - CONTRIBUTING.md -> "Telemetry metric naming" is the authoritative rule
 *    list, alongside the sibling span-attribute convention.
 *  - `.github/scripts/otel-naming/README.md` describes the enforcing rules
 *    I (no literals), J (suffix conventions) and K (expected_metrics.json).
 *  - docs/telemetry-runbook.md -> "Adding a New Metric" is the walkthrough for
 *    adding one, and shows the declare-then-emit pattern.
 *
 *  Naming rules (enforced by the checker's Rule J):
 *  - Bare `lower_snake_case`, with no `xrpld_` prefix. Nothing in the export
 *    path adds a prefix, so queries use the bare name.
 *  - A monotonic counter ends in `_total`, so `rate()` over it reads correctly
 *    and a reader can tell it from a gauge at a glance.
 *  - A duration carries its unit as the suffix: `_us`, `_ms` or `_seconds`.
 *    These instruments set no OTel `unit`, so the name is the only place the
 *    unit shows.
 *  - A gauge that is a snapshot of current state takes no suffix
 *    (`jobq_saturation`, `sync_state`).
 *  - Label VALUES are declared here only when they come from a fixed set that
 *    the code itself writes (`namespace lval`), which is what keeps series
 *    cardinality bounded. A value derived from runtime data -- a site URI, a
 *    peer address, a ledger hash -- is deliberately NOT declared here and must
 *    never become a label on a metric.
 *
 *  Why `constexpr char[]` and not the `makeStr`/`StaticStr` DSL that
 *  `SpanNames.h` uses: the OTel C++ API takes `nostd::string_view`, which in
 *  this build (`OPENTELEMETRY_STL_VERSION` unset, so the back-ported class is
 *  used) constructs only from `char const*`, `std::string` or
 *  `(char const*, size)`. It has NO constructor from `std::string_view`, so
 *  neither `StaticStr` (which converts to `std::string_view`) nor a
 *  `constexpr std::string_view` compiles in an instrument-name or label-key
 *  position -- both were tried and both fail with "no viable conversion".
 *  A `constexpr char[]` decays to `char const*` and binds directly. This also
 *  matches the precedent already in MetricsRegistry.cpp
 *  (`kJobQueuedDurationUs`).
 *
 * Example usage -- a labelled counter at an emit site:
 * @code
 * XRPL_METRIC_COUNTER_INC_LABELED(
 *     app_,
 *     metric::dnsResolveTotal,
 *     dnsResolveTotalDesc,
 *     {{label::outcome,
 *       std::string(
 *           resolved ? lval::dns_resolve::resolved : lval::dns_resolve::empty)}});
 * @endcode
 *
 * Example usage -- an observable gauge and its sub-metric discriminators:
 * @code
 * syncStateGauge_ = core_.meter()->CreateInt64ObservableGauge(
 *     metric::syncState, "Sync-pipeline health signals");
 * // ... inside the callback:
 * observe(lval::sync_state::ledgersBehind, ops.getLedgersBehindNetwork());
 * @endcode
 *
 * Example usage -- edge case: a value that must NOT be a constant. The site
 * URI is runtime data, so only the KEY is named here; declaring the value
 * would imply a bounded set that does not exist. Note the value is built from
 * the PARSED url, not the configured string: the config accepts userinfo and a
 * query, and either would otherwise ride the label into Prometheus.
 * @code
 * auto const& url = sites_[siteIdx].loadedResource->pUrl;
 * std::string site = url.scheme + "://" + url.domain;
 * site += url.path.substr(0, url.path.find_first_of("?#"));
 * XRPL_METRIC_COUNTER_INC_LABELED(
 *     app_, metric::unlFetchTotal, "...",
 *     {{label::site, site}, {label::outcome, std::string(outcome)}});
 * @endcode
 *
 * @note Header-only and dependency-free: nothing here includes an OTel or an
 *       xrpld header, so `src/tests/xrpld/telemetry/MetricMacros.cpp` can
 *       include it although its test binary links no xrpld code. The
 *       constants are `inline constexpr`, so they contribute no symbol to link
 *       against.
 * @note Not guarded by `XRPL_ENABLE_TELEMETRY`, for the same reason
 *       `SpanNames.h` is not: call sites name these constants even where the
 *       macros expand to no-ops, and the compiler elides any constant whose
 *       only uses are in dead code.
 * @note Every constant is a compile-time value with no mutable state, so all
 *       of them are safe to read concurrently from any thread.
 */

#include <array>
#include <utility>

namespace xrpl::telemetry {

/**
 * Instrument names -- the metric name as it reaches the OTel meter.
 *
 * Grouped by the question each set of signals answers. The last group holds
 * instruments that share a name family with a set above, plus
 * `nodestore_state`.
 *
 * A name is declared here however its instrument is created. A call-site
 * `XRPL_METRIC_*` macro creates it lazily, and a `Create*` call in
 * MetricsRegistry.cpp or AppMetricGauges.cpp creates it eagerly. The
 * dashboards cannot tell the two apart.
 */
namespace metric {

// ===== Bootstrap: getting a fresh node its first peers and its first UNL =====

/**
 * Time to resolve one configured peer hostname.
 */
inline constexpr char dnsResolveLatencyMs[] = "dns_resolve_latency_ms";
/**
 * Peer hostname resolutions, split by whether any address came back.
 */
inline constexpr char dnsResolveTotal[] = "dns_resolve_total";
/**
 * Time from starting an outbound dial to its terminal outcome.
 */
inline constexpr char overlayDialLatencyMs[] = "overlay_dial_latency_ms";
/**
 * Outbound peer connection attempts, by terminal outcome.
 */
inline constexpr char overlayConnectTotal[] = "overlay_connect_total";
/**
 * Peer handshakes this node rejected, by reason.
 */
inline constexpr char handshakeNegotiationFailTotal[] = "handshake_negotiation_fail_total";
/**
 * Validator-list fetch attempts, by site and outcome.
 */
inline constexpr char unlFetchTotal[] = "unl_fetch_total";
/**
 * Trusted UNL key count against the required quorum.
 *
 * A gauge, not a counter: both series are current state, and the useful read
 * is the difference between them.
 */
inline constexpr char unlQuorum[] = "unl_quorum";
/**
 * Network close-time offset from the local clock.
 */
inline constexpr char clockCloseOffsetSeconds[] = "clock_close_offset_seconds";

// ===== Sync state: why this node is not FULL yet =============================

/**
 * Operating-mode transitions, labelled with the mode pair.
 */
inline constexpr char stateChangesTotal[] = "state_changes_total";
/**
 * Four sync-pipeline health signals, split by the `metric` label.
 */
inline constexpr char syncState[] = "sync_state";
/**
 * Main-loop stall episodes. Cumulative, so `rate()` gives episodes/sec.
 */
inline constexpr char serverStallEventsTotal[] = "server_stall_events_total";

// ===== Acquire / SHAMap: is ledger data actually arriving? ===================

/**
 * Aggregate ledger-acquire progress across all in-flight acquires.
 */
inline constexpr char syncAcquire[] = "sync_acquire";
/**
 * SHAMap tree-node cache hit rate, 0.0-1.0.
 */
inline constexpr char shamapCacheHitRate[] = "shamap_cache_hit_rate";
/**
 * Ledger acquires by where the data came from (local store vs network).
 */
inline constexpr char syncAcquireSourceTotal[] = "sync_acquire_source_total";
/**
 * Acquire timeouts where not one new node arrived.
 */
inline constexpr char syncAcquireNoProgressTotal[] = "sync_acquire_no_progress_total";
/**
 * SHAMap nodes received during an acquire, by per-node outcome.
 */
inline constexpr char syncAddnodeTotal[] = "sync_addnode_total";

// ===== JobQueue: is the worker pool the bottleneck? ==========================

/**
 * Worker-pool saturation: tasks in flight, threads, and jobs queued.
 */
inline constexpr char jobqSaturation[] = "jobq_saturation";
/**
 * Jobs whose run time reached LoadMonitor's 1 s warn threshold, by job type.
 * An exact counter for a process-wide freeze; the spans say what caused it.
 */
inline constexpr char jobqStallTotal[] = "jobq_stall_total";

// ===== Quorum and publish: can this node accept and publish a ledger? =======

/**
 * Pre-accept quorum gate and publish lag, split by the `metric` label.
 */
inline constexpr char ledgerQuorumPublish[] = "ledger_quorum_publish";
/**
 * Pre-accept gate rejections for being below quorum.
 */
inline constexpr char ledgerQuorumShortfallTotal[] = "ledger_quorum_shortfall_total";

// ===== Back-fill persistence: is history repair making progress? =============

/**
 * Replay sub-acquires that fell back to a full ledger acquire, by stage.
 */
inline constexpr char ledgerReplayFallbackTotal[] = "ledger_replay_fallback_total";
/**
 * Ledger replay tasks by terminal outcome.
 */
inline constexpr char ledgerReplayOutcomeTotal[] = "ledger_replay_outcome_total";
/**
 * Forced jumps of the last closed ledger to a divergent chain.
 */
inline constexpr char ledgerJumpTotal[] = "ledger_jump_total";

// ===== Peer supply: what this node's peers can and will serve ===============

/**
 * Peer coverage of the ledger sequence range this node still needs.
 */
inline constexpr char peerLedgerSupply[] = "peer_ledger_supply";
/**
 * Inbound peer connection attempts, by terminal outcome.
 */
inline constexpr char peerAcceptTotal[] = "peer_accept_total";
/**
 * Peer disconnects, by cause and connection direction.
 */
inline constexpr char peerDisconnectTotal[] = "peer_disconnect_total";
/**
 * Relayed transactions this node did not process, by reason.
 */
inline constexpr char peerTxRejectedTotal[] = "peer_tx_rejected_total";
/**
 * Peer data requests this node declined to serve, by kind and cause.
 */
inline constexpr char serveRefusedTotal[] = "serve_refused_total";
/**
 * PeerFinder slots, dials in flight, and address-cache sizes.
 */
inline constexpr char peerfinderSlotCensus[] = "peerfinder_slot_census";
/**
 * Amendment-block warning and the countdown to this node ceasing to validate.
 */
inline constexpr char amendmentBlock[] = "amendment_block";

// ===== Consensus =============================================================

/**
 * Wall-clock duration of a completed consensus round.
 */
inline constexpr char consensusRoundDurationMs[] = "consensus_round_duration_ms";
/**
 * Rounds where the network's preferred ledger differed from ours. One
 * increment per transition into WrongLedger, labelled with the mode being
 * left. WrongLedger itself is therefore never a value of the label.
 */
inline constexpr char consensusViewChangeTotal[] = "consensus_view_change_total";

// ===== Sweep: what the periodic cache sweep costs ============================
//
// The sweep runs every `SizedItem::SweepInterval` seconds (10 s on a tiny node
// through 120 s on a huge one), so these three emit sites are cold: one
// histogram Record and two counter Adds per sweep is free at that cadence.

/**
 * Wall-clock duration of the `malloc_trim` call that ends every cache sweep.
 *
 * The cost of returning free heap pages to the kernel scales with the resident
 * heap, so this is the signal that a node with a large existing database pays a
 * per-sweep penalty a fresh node does not.
 */
inline constexpr char sweepMallocTrimUs[] = "sweep_malloc_trim_us";
/**
 * Minor page faults taken *inside* the `malloc_trim` call.
 *
 * Cumulative, so `rate()` gives faults/sec. Scoped to the trim call only. So it
 * proves the trim itself faults, not that the trim causes later faults as the
 * caches refill.
 */
inline constexpr char sweepMallocTrimMinorFaultsTotal[] = "sweep_malloc_trim_minor_faults_total";
/**
 * Resident kilobytes the trim actually returned to the kernel.
 *
 * Cumulative and clamped at zero per sweep: a trim that reclaimed nothing, or
 * during which another thread grew the heap faster than the trim shrank it,
 * contributes 0 rather than a negative amount.
 */
inline constexpr char sweepMallocTrimReclaimedKbTotal[] = "sweep_malloc_trim_reclaimed_kb_total";

// ===== Rotation: the extra writes an online_delete rotation performs =========

/**
 * Nodes re-stored by `copyNode` because they were missing from both backends.
 *
 * Each is a clean node reachable from the validated state map. Its only
 * on-disk copy lived in a backend an earlier rotation removed, so the rotation
 * writes it again.
 */
inline constexpr char rotationCopyNodeRestoreTotal[] = "rotation_copy_node_restore_total";
/**
 * Rotation state: whether one is running, and the copy-forward write total.
 *
 * A gauge, not a counter, because the two readings are polled from the node
 * store rather than pushed: `in_flight` is current state and `copy_forward` is a
 * cumulative total the nodestore already keeps. Observed by its own callback,
 * `AppMetricGauges::registerRotationStateGauge()`, which polls the
 * `DatabaseRotating` accessors the way `registerNodeStoreGauge` polls the node
 * store. So the libxrpl nodestore needs no telemetry code.
 */
inline constexpr char rotationState[] = "rotation_state";

/**
 * Seconds spent in one online-delete rotation phase, recorded once per phase
 * end. Labelled by `stage`; see lval::rotation_phase. A health_wait inside a
 * phase is recorded as its own stage and left out of that phase's time.
 */
inline constexpr char rotationPhaseDurationSeconds[] = "rotation_phase_duration_seconds";

/**
 * Keys the rotation's cache freshen fetched, and how many were only in the
 * archive. Labelled `cache` (which cache) and `outcome` (`fetched` or
 * `copied`). Two Adds for each cache a rotation freshens, never one per
 * key. The ratio copied/fetched is the freshen's yield, which no other
 * metric measures.
 */
inline constexpr char rotationFreshenKeysTotal[] = "rotation_freshen_keys_total";

// ===== Instruments pulled in by the family ratchet ===========================
//
// The checker's Rule I bans literal metric names per FAMILY (the first
// underscore segment), and one constant opts its whole family in. So once a
// name above is declared, its siblings must be declared too. Most of these
// share a family with a name above: `ledger_`, `server_`, `peer_` and
// `state_`. `nodestore_state` has no sibling above, and declaring it puts
// the `nodestore_` family under Rule I as well.
//
// A literal name in a family with no constant is reported as a Rule L
// warning, so those families stay visible.

/**
 * Built-vs-validated ledger mismatches, by reason. Not
 * ledger_history_mismatch_total: the beast::insight counter in LedgerHistory
 * already exports that name for the same event.
 */
inline constexpr char ledgerHashMismatchTotal[] = "ledger_hash_mismatch_total";
/**
 * Ledger fee and economy readings.
 */
inline constexpr char ledgerEconomy[] = "ledger_economy";
/**
 * NodeStore I/O counters, queue depth and write load.
 */
inline constexpr char nodestoreState[] = "nodestore_state";
/**
 * Server-level health readings.
 */
inline constexpr char serverInfo[] = "server_info";
/**
 * Peer-network quality readings.
 */
inline constexpr char peerQuality[] = "peer_quality";
/**
 * Node state and operating-mode tracking.
 */
inline constexpr char stateTracking[] = "state_tracking";

}  // namespace metric

/**
 * Descriptions of the call-site counters pre-registered at startup. Each is
 * named after its counter in `namespace metric`, plus `Desc`.
 *
 * The recording site and the pre-registration must pass the same text. The
 * SDK shares one storage only between instruments whose name, kind, unit and
 * description all match. A second spelling would export a second stream, and
 * the pre-registered zero would sit on the wrong one.
 *
 * They sit outside `namespace metric`, under names of their own, because the
 * naming checker reads every `char[]` in that namespace as an instrument name,
 * and maps constants to names by bare identifier.
 */
/** @{ */
inline constexpr char dnsResolveTotalDesc[] = "Peer hostname resolutions, by outcome";
inline constexpr char overlayConnectTotalDesc[] =
    "Outbound peer connection attempts, by terminal outcome";
inline constexpr char handshakeNegotiationFailTotalDesc[] =
    "Peer handshake negotiations rejected, by reason";
inline constexpr char stateChangesTotalDesc[] = "Total operating mode changes";
inline constexpr char syncAcquireSourceTotalDesc[] = "Ledger acquires by where the data came from";
inline constexpr char syncAcquireNoProgressTotalDesc[] =
    "Ledger-acquire timeouts where no new node arrived";
inline constexpr char syncAddnodeTotalDesc[] =
    "SHAMap nodes received during ledger acquire, by outcome";
inline constexpr char ledgerQuorumShortfallTotalDesc[] =
    "Pre-accept gate rejections because trusted validations were below quorum";
inline constexpr char ledgerReplayFallbackTotalDesc[] =
    "Replay sub-acquires that fell back to a full ledger acquire";
inline constexpr char ledgerReplayOutcomeTotalDesc[] = "Ledger replay tasks by terminal outcome";
inline constexpr char ledgerJumpTotalDesc[] =
    "Forced jumps of the last closed ledger to a divergent chain";
inline constexpr char peerAcceptTotalDesc[] =
    "Inbound peer connection attempts, by terminal outcome";
inline constexpr char peerDisconnectTotalDesc[] =
    "Peer disconnects, by cause and connection direction";
inline constexpr char peerTxRejectedTotalDesc[] = "Relayed transactions not processed, by reason";
inline constexpr char serveRefusedTotalDesc[] =
    "Peer data requests this node declined to serve, by request kind and cause";
inline constexpr char consensusViewChangeTotalDesc[] =
    "Consensus rounds whose preferred ledger diverged from the local one";
inline constexpr char sweepMallocTrimMinorFaultsTotalDesc[] =
    "Minor page faults taken inside the sweep's malloc_trim call";
inline constexpr char sweepMallocTrimReclaimedKbTotalDesc[] =
    "Resident kilobytes returned to the OS by the sweep's malloc_trim";
inline constexpr char rotationCopyNodeRestoreTotalDesc[] =
    "Nodes re-stored during rotation because they were missing from both backends";
inline constexpr char rotationFreshenKeysTotalDesc[] =
    "Keys the rotation's cache freshen fetched, and how many were only in the archive";
/** @} */

/**
 * Label keys -- the dimension names attached to a metric datapoint.
 *
 * Every key here is bounded by design: the values it can take are either a
 * fixed set declared in `namespace lval` below, or a small enumeration the
 * code derives (an operating mode, a job type). A key whose values are
 * unbounded runtime data would mint one time series per distinct value, so no
 * such key is declared.
 */
namespace label {

/**
 * Sub-metric discriminator on a multi-series gauge.
 *
 * A pattern many observable gauges in AppMetricGauges.cpp use: one instrument
 * carries several related readings, told apart by this label rather than by
 * being separate instruments.
 */
inline constexpr char metric[] = "metric";
/**
 * NodeStore backend the node reads from, as its factory names it ("NuDB",
 * "RocksDB", "Memory", "none"). One value per process: the type comes from
 * `[node_db]` and does not change at runtime.
 */
inline constexpr char backend[] = "backend";
/**
 * Job type, as produced by `JobTypes::name()`.
 */
inline constexpr char jobType[] = "job_type";
/**
 * Which producer submitted a job, within its job type.
 *
 * A job type has several producers (`RcvGetLedger` and `RcvGetObjByHash` both
 * run as `JtLedgerReq`), so this is what attributes a latency spike to one of
 * them. Bounded by `MetricsRegistry::sanitiseHandler()`, which folds any job
 * name that is not all ASCII letters -- the ones embedding a ledger sequence
 * -- down to a single `other` value.
 */
inline constexpr char handler[] = "handler";
/**
 * Terminal result of a bounded operation.
 */
inline constexpr char outcome[] = "outcome";
/**
 * Cause of a rejection, refusal or teardown.
 */
inline constexpr char reason[] = "reason";
/**
 * Configured validator-list site URI. The one key bounded by the config
 * rather than by the code: at most one value per configured site.
 */
inline constexpr char site[] = "site";
/**
 * Operating mode a transition started from.
 */
inline constexpr char from[] = "from";
/**
 * Operating mode a transition ended at.
 */
inline constexpr char to[] = "to";
/**
 * Where acquired ledger data came from.
 */
inline constexpr char source[] = "source";
/**
 * Which stage of a multi-step pipeline the event belongs to.
 */
inline constexpr char stage[] = "stage";
/**
 * Which in-memory cache a rotation freshen step worked on. Values in
 * lval::freshen_cache. Empty on rotation stages that have no cache, which
 * Prometheus reads as the label being absent.
 */
inline constexpr char cache[] = "cache";
/**
 * Connection direction, inbound or outbound.
 */
inline constexpr char direction[] = "direction";
/**
 * Which kind of peer data request is being described.
 */
inline constexpr char request[] = "request";
/**
 * Consensus mode being left when a view change is counted.
 */
inline constexpr char consensusMode[] = "consensus_mode";

}  // namespace label

/**
 * Bounded label values -- the fixed value sets the code itself writes.
 *
 * Nested by the instrument (or the gauge) that owns the set, because the same
 * word means different things in different sets and a flat namespace would let
 * two of them collide. A value is declared here only when the code chooses it
 * from a fixed list; anything derived from runtime data stays out.
 *
 * The value set of a counter that is pre-registered at startup also has a
 * list beside it that pre-registration iterates: `all`, or `emittedPairs` for
 * a two-label counter whose pairings cannot all occur. A value left out of its
 * list gets no zero series, so its first event reads as 0 again.
 */
namespace lval {

// ===== Shared outcome/direction slugs =======================================

/**
 * Values shared by more than one instrument. Declared once so two instruments
 * that mean the same thing cannot spell it differently.
 *
 * `self_connection` is one such. A dial ends `overlay_connect_total` with it
 * when PeerFinder finds the dial came back in to this node. The handshake
 * labels `handshake_negotiation_fail_total` with it when the peer presents
 * this node's own node key.
 */
inline constexpr char timeout[] = "timeout";
inline constexpr char notFound[] = "not_found";
inline constexpr char inbound[] = "inbound";
inline constexpr char outbound[] = "outbound";
inline constexpr char selfConnection[] = "self_connection";

/**
 * `overlay_connect_total` outcomes: how an outbound dial ended. The `peer.dial`
 * span's `outcome` attribute takes these same values, from
 * `peer_span::val` in PeerSpanNames.h.
 *
 * - connected:       the peer was activated and added to the overlay.
 * - tcp_fail:        the TCP connect or local-endpoint read failed.
 * - tls_fail:        the TLS handshake failed, or a read taken just after it
 *                    did: the local endpoint, or the shared value the HTTP
 *                    upgrade needs.
 * - self_connection: TLS succeeded and then PeerFinder found the dial had
 *                    come back in to this node: it had dialled itself.
 * - upgrade_fail:    TLS succeeded but the HTTP upgrade, protocol negotiation
 *                    or activation was rejected.
 * - timeout:         the attempt never reached any terminal state in time.
 *
 * `self_connection` is kept apart from `tls_fail` because no peer failed: the
 * address was this node's own. It can come from [ips] or [ips_fixed], or from
 * an address a peer sent. PeerFinder stores those without checking them
 * against its own, and can check a dial only once it connects.
 */
namespace overlay_connect {
inline constexpr char connected[] = "connected";
inline constexpr char tcpFail[] = "tcp_fail";
inline constexpr char tlsFail[] = "tls_fail";
inline constexpr char upgradeFail[] = "upgrade_fail";
/**
 * All six outcomes, for pre-registration: the four above and the shared
 * `self_connection` and `timeout`.
 */
inline constexpr std::array all{connected, tcpFail, tlsFail, selfConnection, upgradeFail, timeout};
}  // namespace overlay_connect

/**
 * `dns_resolve_total` outcomes: did the resolver return any address?
 */
namespace dns_resolve {
inline constexpr char resolved[] = "resolved";
inline constexpr char empty[] = "empty";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{resolved, empty};
}  // namespace dns_resolve

/**
 * `peer_accept_total` outcomes -- the nine exits of the inbound-accept path.
 *
 * Every exit records one of these, so the counter's total equals the number of
 * inbound attempts and an unexplained gap is impossible.
 */
namespace peer_accept {
inline constexpr char localEndpointFail[] = "local_endpoint_fail";
inline constexpr char resourceLimit[] = "resource_limit";
inline constexpr char noSlot[] = "no_slot";
inline constexpr char notPeerRequest[] = "not_peer_request";
inline constexpr char protocolMismatch[] = "protocol_mismatch";
inline constexpr char badCookie[] = "bad_cookie";
inline constexpr char slotRefused[] = "slot_refused";
inline constexpr char accepted[] = "accepted";
inline constexpr char handshakeError[] = "handshake_error";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{
    localEndpointFail,
    resourceLimit,
    noSlot,
    notPeerRequest,
    protocolMismatch,
    badCookie,
    slotRefused,
    accepted,
    handshakeError,
};
}  // namespace peer_accept

/**
 * `handshake_negotiation_fail_total` reasons -- one per rejection point in
 * the handshake verifier, which checks the headers the peer sent.
 *
 * Split by reason because the causes differ, and some point at this node
 * rather than at the peer:
 * - local_ip_mismatch:  the public IP the peer claims is not the address this
 *                       node sees it at: the peer's public_ip, or a NAT.
 * - remote_ip_mismatch: the peer sees this node at an address other than this
 *                       node's public_ip: this node's setting, or a NAT.
 * - clock_skew:         the two clocks differ by more than the tolerance. If
 *                       most peers fail this way, this node's clock is the
 *                       likely one.
 * - self_connection:    the peer presented this node's own node key: the
 *                       connection came back to this node, or another server
 *                       uses the same key.
 */
namespace handshake_fail {
inline constexpr char invalidServerDomain[] = "invalid_server_domain";
inline constexpr char invalidNetworkId[] = "invalid_network_id";
inline constexpr char wrongNetwork[] = "wrong_network";
inline constexpr char invalidClockTimestamp[] = "invalid_clock_timestamp";
inline constexpr char clockSkew[] = "clock_skew";
inline constexpr char unsupportedKeyType[] = "unsupported_key_type";
inline constexpr char badPublicKey[] = "bad_public_key";
inline constexpr char noSessionSignature[] = "no_session_signature";
inline constexpr char sessionVerifyFailed[] = "session_verify_failed";
inline constexpr char invalidLocalIp[] = "invalid_local_ip";
inline constexpr char localIpMismatch[] = "local_ip_mismatch";
inline constexpr char invalidRemoteIp[] = "invalid_remote_ip";
inline constexpr char remoteIpMismatch[] = "remote_ip_mismatch";
/**
 * All 14 reasons, for pre-registration: the ones above and the shared
 * `self_connection`.
 */
inline constexpr std::array all{
    invalidServerDomain,
    invalidNetworkId,
    wrongNetwork,
    invalidClockTimestamp,
    clockSkew,
    unsupportedKeyType,
    badPublicKey,
    noSessionSignature,
    sessionVerifyFailed,
    selfConnection,
    invalidLocalIp,
    localIpMismatch,
    invalidRemoteIp,
    remoteIpMismatch,
};
}  // namespace handshake_fail

/**
 * `unl_fetch_total` outcomes for the transport-level failures.
 *
 * The success path instead labels with `to_string(ListDisposition)`, whose
 * values are owned by the protocol enum and are therefore not restated here --
 * duplicating them would create a second place to update when a disposition is
 * added.
 */
namespace unl_fetch {
inline constexpr char fetchError[] = "fetch_error";
inline constexpr char badStatus[] = "bad_status";
inline constexpr char parseError[] = "parse_error";
}  // namespace unl_fetch

/**
 * `unl_quorum` sub-metrics: the trusted-key count and the bar it must clear.
 */
namespace unl_quorum {
inline constexpr char trustedKeys[] = "trusted_keys";
inline constexpr char quorum[] = "quorum";
// 1 while the validator list has disabled quorum, 0 otherwise. A separate
// boolean rather than a sentinel value on `quorum` itself: a number that large
// plotted on a shared axis flattens the trusted-key line to the baseline,
// hiding the very failure it would mark.
inline constexpr char quorumDisabled[] = "quorum_disabled";
}  // namespace unl_quorum

/**
 * `clock_close_offset_seconds` sub-metric.
 */
namespace clock_offset {
inline constexpr char offset[] = "offset";
}  // namespace clock_offset

/**
 * `sync_state` sub-metrics -- the four "why am I not FULL" signals.
 *
 * `initial_full_duration_us` reads zero until the node first reaches FULL,
 * which is the state this gauge exists to make visible rather than a missing
 * value.
 */
namespace sync_state {
inline constexpr char initialFullDurationUs[] = "initial_full_duration_us";
inline constexpr char networkLedgerGate[] = "network_ledger_gate";
inline constexpr char serverStallSeconds[] = "server_stall_seconds";
inline constexpr char ledgersBehind[] = "ledgers_behind";
}  // namespace sync_state

/**
 * `sync_acquire` sub-metrics -- aggregate acquire progress.
 *
 * The two `missing_*_max` series are the stuck-detector: flat and non-zero
 * across collection ticks means the acquire will never finish, while shrinking
 * means slow but alive. `in_flight` is the context that tells idle from stuck.
 */
namespace sync_acquire {
inline constexpr char missingStateNodesMax[] = "missing_state_nodes_max";
inline constexpr char missingTxNodesMax[] = "missing_tx_nodes_max";
inline constexpr char receivedDataDepth[] = "received_data_depth";
inline constexpr char inFlight[] = "in_flight";
}  // namespace sync_acquire

/**
 * `shamap_cache_hit_rate` sub-metric: which cache the rate describes.
 */
namespace shamap_cache {
inline constexpr char treenode[] = "treenode";
}  // namespace shamap_cache

/**
 * `sync_acquire_source_total` sources: served locally or fetched from peers.
 */
namespace acquire_source {
inline constexpr char local[] = "local";
inline constexpr char network[] = "network";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{local, network};
}  // namespace acquire_source

/**
 * `sync_addnode_total` outcomes -- the per-node verdict on received SHAMap data.
 *
 * The split is what separates real progress (`good`) from wasted bandwidth
 * (`duplicate`) and a misbehaving peer (`invalid`); traffic-level metrics show
 * all three as healthy throughput.
 */
namespace addnode {
inline constexpr char good[] = "good";
inline constexpr char duplicate[] = "duplicate";
inline constexpr char invalid[] = "invalid";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{good, duplicate, invalid};
}  // namespace addnode

/**
 * `jobq_saturation` sub-metrics: the numerator, denominator and the backlog.
 */
namespace jobq_saturation {
inline constexpr char runningTasks[] = "running_tasks";
inline constexpr char workerThreads[] = "worker_threads";
inline constexpr char totalWaiting[] = "total_waiting";
}  // namespace jobq_saturation

/**
 * `peer_ledger_supply` sub-metrics: who can serve what this node needs.
 */
namespace peer_supply {
inline constexpr char peersReporting[] = "peers_reporting";
inline constexpr char peersAhead[] = "peers_ahead";
inline constexpr char peersServingValidated[] = "peers_serving_validated";
inline constexpr char peersServingNext[] = "peers_serving_next";
inline constexpr char supplyMinSeq[] = "supply_min_seq";
inline constexpr char supplyMaxSeq[] = "supply_max_seq";
}  // namespace peer_supply

/**
 * `peerfinder_slot_census` sub-metrics -- slots, dials and address caches.
 *
 * `connecting` non-zero while `out_active` stays under `out_max` is the
 * "starting dials and never completing them" case; both caches at zero on a
 * fresh node means there is nothing left to dial at all.
 */
namespace slot_census {
inline constexpr char outActive[] = "out_active";
inline constexpr char outMax[] = "out_max";
inline constexpr char inActive[] = "in_active";
inline constexpr char inMax[] = "in_max";
inline constexpr char connecting[] = "connecting";
inline constexpr char fixedConfigured[] = "fixed_configured";
inline constexpr char fixedActive[] = "fixed_active";
inline constexpr char bootcache[] = "bootcache";
inline constexpr char livecache[] = "livecache";
}  // namespace slot_census

/**
 * `amendment_block` sub-metrics: the warning flag and the countdown.
 */
namespace amendment_block {
inline constexpr char warned[] = "warned";
inline constexpr char secondsToBlock[] = "seconds_to_block";
}  // namespace amendment_block

/**
 * `rotation_state` sub-metrics: is a rotation running, and how many extra
 * writes have rotations caused.
 *
 * Read together: a `copy_forward` total that climbs while `in_flight` is 1 is
 * the rotation doing its extra writes, which is the expected shape. The same
 * total climbing while `in_flight` is 0 would mean the flag leaked, not that
 * rotation is cheap.
 */
namespace rotation_state {
inline constexpr char inFlight[] = "in_flight";
inline constexpr char copyForward[] = "copy_forward";
}  // namespace rotation_state

/**
 * `stage` values for rotation_phase_duration_seconds. Identical to the
 * child span suffixes in SHAMapStoreSpanNames.h so a panel can join the two.
 */
namespace rotation_phase {
inline constexpr char clearPrior[] = "clear_prior";
inline constexpr char copy[] = "copy";
inline constexpr char freshenFetch[] = "freshen.fetch";
inline constexpr char newBackend[] = "new_backend";
inline constexpr char clearCaches[] = "clear_caches";
inline constexpr char swap[] = "swap";
inline constexpr char healthWait[] = "health_wait";
}  // namespace rotation_phase

/**
 * `cache` values for the rotation freshen: the SHAMap tree-node cache and the
 * master transaction cache, the two caches SHAMapStoreImp::freshenCaches
 * walks.
 */
namespace freshen_cache {
inline constexpr char treenode[] = "treenode";
inline constexpr char masterTx[] = "master_tx";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{treenode, masterTx};
}  // namespace freshen_cache

/**
 * `outcome` values for rotation_freshen_keys_total. `fetched` is every key
 * the freshen asked the node store for; `copied` is the subset that was only
 * in the archive and had to be written to the writable backend.
 */
namespace freshen_outcome {
inline constexpr char fetched[] = "fetched";
inline constexpr char copied[] = "copied";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{fetched, copied};
}  // namespace freshen_outcome

/**
 * `metric` values added to the cache_metrics gauge for lock-hold peaks.
 */
namespace cache_metrics {
inline constexpr char treenodeLockHoldPeakUs[] = "treenode_lock_hold_peak_us";
inline constexpr char fullbelowLockHoldPeakUs[] = "fullbelow_lock_hold_peak_us";
}  // namespace cache_metrics

/**
 * `ledger_quorum_publish` sub-metrics: the gate, and how late publish is.
 */
namespace quorum_publish {
inline constexpr char trustedValidationTally[] = "trusted_validation_tally";
inline constexpr char quorumTarget[] = "quorum_target";
inline constexpr char timeToFirstValidatedUs[] = "time_to_first_validated_us";
inline constexpr char publishLag[] = "publish_lag";
}  // namespace quorum_publish

/**
 * `ledger_quorum_shortfall_total` stage: which gate did the rejecting.
 */
namespace quorum_shortfall {
inline constexpr char preAccept[] = "pre_accept";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{preAccept};
}  // namespace quorum_shortfall

/**
 * `ledger_replay_fallback_total` stages: which sub-acquire gave up.
 */
namespace replay_fallback {
inline constexpr char skiplist[] = "skiplist";
inline constexpr char delta[] = "delta";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{skiplist, delta};
}  // namespace replay_fallback

/**
 * `ledger_replay_outcome_total` outcomes -- the four terminal states of a
 * replay task. `timeout` is the shared slug above.
 */
namespace replay_outcome {
inline constexpr char success[] = "success";
inline constexpr char buildFailed[] = "build_failed";
inline constexpr char parameterFailed[] = "parameter_failed";
/**
 * All four outcomes, for pre-registration: the three above and the shared
 * `timeout`.
 */
inline constexpr std::array all{success, buildFailed, parameterFailed, timeout};
}  // namespace replay_outcome

/**
 * `peer_disconnect_total` reasons -- why a peer connection closed.
 *
 * The split separates a slow peer or path (`large_sendq`), a peer that used
 * up its resource allowance (`charge_resources`), a topology or network
 * fault (`not_useful`, `ping_timeout`), and a failed read (`read_error`);
 * each calls for a different response. A failed read includes a peer
 * closing the link, since PeerImp drops a peer without starting a TLS
 * shutdown; that is why `graceful` is rare between xrpld nodes.
 * `unknown` is the initial value and appears when a teardown path set no
 * cause, so an unattributed disconnect is visible rather than absent.
 */
namespace disconnect {
inline constexpr char unknown[] = "unknown";
inline constexpr char malformedHandshake[] = "malformed_handshake";
inline constexpr char stopping[] = "stopping";
inline constexpr char chargeResources[] = "charge_resources";
inline constexpr char timerError[] = "timer_error";
inline constexpr char largeSendq[] = "large_sendq";
inline constexpr char notUseful[] = "not_useful";
inline constexpr char pingTimeout[] = "ping_timeout";
inline constexpr char shutdown[] = "shutdown";
inline constexpr char sharedValue[] = "shared_value";
inline constexpr char writeError[] = "write_error";
inline constexpr char graceful[] = "graceful";
inline constexpr char readError[] = "read_error";
/**
 * Every (reason, direction) pair PeerImp::close() can report, for
 * pre-registration.
 *
 * Every reason can end either kind of connection except two. `shared_value`
 * is set only by doAccept(), so it only ends inbound connections.
 * `not_useful` is set only for a peer this node dialled, so it only ends
 * outbound ones. A new reason must add its pairs here, or its first
 * disconnect reads as 0.
 */
inline constexpr std::array emittedPairs{
    std::pair{unknown, inbound},
    std::pair{unknown, outbound},
    std::pair{malformedHandshake, inbound},
    std::pair{malformedHandshake, outbound},
    std::pair{stopping, inbound},
    std::pair{stopping, outbound},
    std::pair{chargeResources, inbound},
    std::pair{chargeResources, outbound},
    std::pair{timerError, inbound},
    std::pair{timerError, outbound},
    std::pair{largeSendq, inbound},
    std::pair{largeSendq, outbound},
    std::pair{notUseful, outbound},
    std::pair{pingTimeout, inbound},
    std::pair{pingTimeout, outbound},
    std::pair{shutdown, inbound},
    std::pair{shutdown, outbound},
    std::pair{sharedValue, inbound},
    std::pair{writeError, inbound},
    std::pair{writeError, outbound},
    std::pair{graceful, inbound},
    std::pair{graceful, outbound},
    std::pair{readError, inbound},
    std::pair{readError, outbound},
};
}  // namespace disconnect

/**
 * `peer_tx_rejected_total` reasons -- why a relayed transaction was not
 * processed.
 *
 * `duplicate` is ordinary relay overlap and dominates, because a peer relays
 * every transaction it hears. `known_bad` and `inner_batch` mean a peer sent
 * traffic it should not, so the split is what separates normal overlap from a
 * misbehaving peer. The total across reasons matches the
 * `transactions_duplicate` traffic category for the first two.
 */
namespace tx_rejected {
inline constexpr char duplicate[] = "duplicate";
inline constexpr char knownBad[] = "known_bad";
inline constexpr char innerBatch[] = "inner_batch";
/**
 * Every value above, for pre-registration.
 */
inline constexpr std::array all{duplicate, knownBad, innerBatch};
}  // namespace tx_rejected

/**
 * `serve_refused_total` request kinds: what the peer had asked for.
 */
namespace serve_request {
inline constexpr char object[] = "object";
inline constexpr char fetchpack[] = "fetchpack";
inline constexpr char txset[] = "txset";
inline constexpr char ledger[] = "ledger";
}  // namespace serve_request

/**
 * `serve_refused_total` reasons: why this node would not answer.
 * `not_found` is the shared slug above.
 *
 * `empty_reply` is the subtle one: the map WAS found, but the reply loop
 * produced no nodes, so the requester still gets nothing and must ask another
 * peer. Counting it as served would make a node that answers every request
 * with an empty payload look healthy.
 */
namespace serve_refused {
inline constexpr char sendqFull[] = "sendq_full";
inline constexpr char loadShed[] = "load_shed";
inline constexpr char badType[] = "bad_type";
inline constexpr char noMap[] = "no_map";
inline constexpr char emptyReply[] = "empty_reply";
/**
 * Every (request, reason) pair that a PeerImp::reportServeRefusal() call
 * passes, for pre-registration.
 *
 * Each call site picks the two values together, so most pairings of request
 * and reason never occur, and the full cross product would create series no
 * code can move. A new call site must add its pair here, or its first
 * refusal reads as 0.
 */
inline constexpr std::array emittedPairs{
    std::pair{serve_request::object, sendqFull},
    std::pair{serve_request::fetchpack, loadShed},
    std::pair{serve_request::txset, notFound},
    std::pair{serve_request::txset, emptyReply},
    std::pair{serve_request::ledger, sendqFull},
    std::pair{serve_request::ledger, loadShed},
    std::pair{serve_request::ledger, notFound},
    std::pair{serve_request::ledger, badType},
    std::pair{serve_request::ledger, noMap},
    std::pair{serve_request::ledger, emptyReply},
};
}  // namespace serve_refused

}  // namespace lval

}  // namespace xrpl::telemetry
