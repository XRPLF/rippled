#include <xrpld/app/main/Application.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/AcquireStats.h>
#include <xrpld/app/ledger/InboundLedger.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/InboundTransactions.h>
#include <xrpld/app/ledger/LedgerCleaner.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerPersistence.h>
#include <xrpld/app/ledger/LedgerReplay.h>
#include <xrpld/app/ledger/LedgerReplayer.h>
#include <xrpld/app/ledger/LedgerToJson.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/ledger/OrderBookDBImpl.h>
#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/main/BasicApp.h>
#include <xrpld/app/main/CollectorManager.h>
#include <xrpld/app/main/GRPCServer.h>
#include <xrpld/app/main/LoadManager.h>
#include <xrpld/app/main/NodeIdentity.h>
#include <xrpld/app/main/NodeStoreScheduler.h>
#include <xrpld/app/misc/SHAMapStore.h>
#include <xrpld/app/misc/TxQ.h>
#include <xrpld/app/misc/ValidatorKeys.h>
#include <xrpld/app/misc/ValidatorSite.h>
#include <xrpld/app/misc/make_NetworkOPs.h>
#include <xrpld/app/misc/setup_HashRouter.h>
#include <xrpld/app/rdb/backend/SQLiteDatabase.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/NetworkIDServiceImpl.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/PeerSet.h>
#include <xrpld/overlay/make_Overlay.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/RPCHandler.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/ServerHandler.h>
#include <xrpld/rpc/detail/Handler.h>
#include <xrpld/rpc/detail/PathRequestManager.h>
#include <xrpld/rpc/detail/Pathfinder.h>
#include <xrpld/rpc/detail/RpcSpanNames.h>
#include <xrpld/shamap/NodeFamily.h>
#include <xrpld/telemetry/AppMetricGauges.h>
#include <xrpld/telemetry/MacroCounterPreRegistration.h>
#include <xrpld/telemetry/NodeStoreBackendName.h>

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/MallocTrim.h>
#include <xrpl/basics/ResolverAsio.h>
#include <xrpl/basics/ToString.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/random.h>
#include <xrpl/beast/asio/io_latency_probe.h>
#include <xrpl/beast/core/LexicalCast.h>
#include <xrpl/beast/insight/Event.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/PropertyStream.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/ClosureCounter.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/core/PeerReservationTable.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/core/StartUpType.h>
#include <xrpl/crypto/csprng.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/AmendmentTable.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/PendingSaves.h>
#include <xrpl/ledger/entries/FeeSettingsEntry.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/nodestore/DummyScheduler.h>
#include <xrpl/nodestore/Manager.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>  // IWYU pragma: keep
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STParsedJSON.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/SystemParameters.h>  // IWYU pragma: keep
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/rdb/DatabaseCon.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/resource/ResourceManager.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/server/Wallet.h>
#include <xrpl/server/detail/ServerImpl.h>
#include <xrpl/shamap/FullBelowCache.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapMissingNode.h>
#include <xrpl/shamap/TreeNodeCache.h>
#include <xrpl/telemetry/MetricMacros.h>
#ifdef XRPL_ENABLE_TELEMETRY
// The metric-name constants are named only as macro arguments, which the
// macros drop when telemetry is compiled out.
#include <xrpl/telemetry/MetricNames.h>
#endif
#include <xrpl/telemetry/MetricsRegistry.h>
#include <xrpl/telemetry/PreRegisteredCounters.h>
#include <xrpl/telemetry/SpanGuard.h>
#include <xrpl/telemetry/Telemetry.h>
#include <xrpl/tx/apply.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/lexical_cast/bad_lexical_cast.hpp>
#include <boost/program_options/variables_map.hpp>
#include <boost/system/detail/errc.hpp>
#include <boost/system/detail/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <date/date.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <ios>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace xrpl {

static void
fixConfigPorts(Config& config, Endpoints const& endpoints);

/**
 * Read the native metrics pipeline settings from [telemetry] and [network_id].
 *
 * The identity and TLS values must match what makeTelemetrySetup() gives the
 * trace pipeline, or this node reports two identities. Telemetry does not
 * expose the Setup it parsed, so those keys are read here a second time. The
 * export cadence is the registry's own (10 s) and is not read from config.
 *
 * @param config  The loaded server config.
 * @param nodeKey Base58 node public key, resolved before construction.
 * @return Options for MetricsRegistry's constructor.
 */
static telemetry::MetricsRegistry::Options
makeMetricsRegistryOptions(Config const& config, std::string const& nodeKey)
{
    auto const& section = config.section(Sections::kTelemetry);
    telemetry::MetricsRegistry::Options options;

    // metrics_endpoint is a full URL of its own, not a host to be joined. The
    // default is the one Telemetry::Setup carries, so both pipelines fall back
    // to the same collector.
    options.endpoint = telemetry::Telemetry::Setup{}.metricsEndpoint;
    set(options.endpoint, "metrics_endpoint", section);

    // Same default and same key as makeTelemetrySetup(), so traces and
    // metrics carry one service.name. systemName() is "xrpld".
    options.serviceName = systemName();
    set(options.serviceName, "service_name", section);

    // Not from config: the build's version, the same source the trace
    // resource takes it from.
    options.serviceVersion = build_info::getVersionString();

    // service_instance_id is the label every dashboard filters $node on.
    // xrpl.node.id carries the same key and cannot be overridden by config.
    // Both come from the identity resolveNodeIdentity() decided before
    // construction, the same source Telemetry's own metrics resource uses.
    set(options.serviceInstanceId, "service_instance_id", section);
    if (options.serviceInstanceId.empty())
        options.serviceInstanceId = nodeKey;
    options.nodeId = nodeKey;

    // xrpl.network.id, and the xrpl.network.type label the registry derives
    // from it. Without this the collector's insert rule fills in its own
    // default and a devnet node reports mainnet on this pipeline.
    options.networkId = config.networkId;

    // The exporter connection reads the same four TLS keys the trace exporter
    // does, so one [telemetry] block covers both signals. use_tls is an int
    // compared to 0, matching makeTelemetrySetup().
    int useTls = 0;
    set(useTls, "use_tls", section);
    options.useTls = useTls != 0;
    set(options.tlsCaCertPath, "tls_ca_cert", section);
    set(options.tlsClientCertPath, "tls_client_cert", section);
    set(options.tlsClientKeyPath, "tls_client_key", section);
    return options;
}

// VFALCO TODO Move the function definitions into the class declaration
class ApplicationImp : public Application, public BasicApp
{
private:
    class IOLatencySampler
    {
    private:
        beast::insight::Event event_;
        beast::Journal journal_;
        beast::IOLatencyProbe<std::chrono::steady_clock> probe_;
        std::atomic<std::chrono::milliseconds> lastSample_;
        std::atomic<bool> firstSample_;

    public:
        IOLatencySampler(
            beast::insight::Event ev,
            beast::Journal journal,
            std::chrono::milliseconds interval,
            boost::asio::io_context& ios)
            : event_(std::move(ev)), journal_(journal), probe_(interval, ios), firstSample_(true)
        {
        }

        void
        start()
        {
            probe_.sample(std::ref(*this));
        }

        template <class Duration>
        void
        operator()(Duration const& elapsed)
        {
            using namespace std::chrono;
            auto const lastSample = ceil<milliseconds>(elapsed);

            lastSample_ = lastSample;

            // Always emit the first sample so the series exists downstream
            // even on an idle node. After that, only samples of 10 ms or more
            // go to event_. lastSample_ is set on every sample, fast ones included.
            if (firstSample_.exchange(false) || lastSample >= 10ms)
                event_.notify(lastSample);
            if (lastSample >= 500ms)
            {
                JLOG(journal_.warn()) << "io_context latency = " << lastSample.count();
            }
        }

        [[nodiscard]] std::chrono::milliseconds
        get() const
        {
            return lastSample_.load();
        }

        void
        cancel()
        {
            probe_.cancel();
        }

        void
        cancelAsync()
        {
            probe_.cancelAsync();
        }
    };

public:
    // NOLINTBEGIN(readability-identifier-naming)
    std::unique_ptr<Config> config_;
    std::unique_ptr<Logs> logs_;
    std::unique_ptr<TimeKeeper> timeKeeper_;

    std::uint64_t const instanceCookie_;

    beast::Journal journal_;
    std::unique_ptr<perf::PerfLog> perfLog_;
    /**
     * This node's keypair, resolved before construction by
     * resolveNodeIdentity() and persisted by setup(). Declared before
     * telemetry_ because that builds resource attributes from it, and they are
     * immutable once built.
     */
    std::pair<PublicKey, SecretKey> nodeIdentity_;
    std::unique_ptr<telemetry::Telemetry> telemetry_;
    /**
     * OTel metrics pipeline for gap-fill metrics. Its constructor builds the
     * provider and every synchronous instrument (counters and histograms), so
     * it must stay declared after telemetry_ and before every subsystem that
     * records a metric. Declaration order is the whole guarantee.
     */
    std::unique_ptr<telemetry::MetricsRegistry> metricsRegistry_;
    /**
     * The observable gauges, whose callbacks read live application services.
     * Armed later by startTelemetryGauges().
     *
     * Declared after metricsRegistry_ because members are destroyed in reverse
     * declaration order: the gauges hold a MetricsRegistry& and must be
     * destroyed before it.
     */
    std::unique_ptr<telemetry::AppMetricGauges> metricGauges_;
    Application::MutexType masterMutex_;

    // Required by the SHAMapStore
    TransactionMaster txMaster_;

    std::unique_ptr<CollectorManager> collectorManager_;
    std::unique_ptr<JobQueue> jobQueue_;
    NodeStoreScheduler nodeStoreScheduler_;
    std::unique_ptr<SHAMapStore> shaMapStore_;
    PendingSaves pendingSaves_;
    /**
     * Process-wide ledger-acquisition counters, shared by every acquisition.
     * Declared before the ledger services below so it outlives them.
     *
     * Value-initialized here rather than in the constructor's list, because
     * without telemetry its counters hold no state, which leaves the type
     * trivially default constructible; clang-tidy then reports the member as
     * uninitialized. Braces settle it in both builds without touching the
     * long constructor list.
     */
    AcquireStats acquireStats_{};
    std::optional<OpenLedger> openLedger_;

    NodeCache tempNodeCache_;
    CachedSLEs cachedSLEs_;
    std::unique_ptr<NetworkIDService> networkIDService_;
    ValidatorKeys const validatorKeys_;

    std::unique_ptr<resource::Manager> resourceManager_;

    std::unique_ptr<node_store::Database> nodeStore_;
    NodeFamily nodeFamily_;
    std::unique_ptr<OrderBookDB> orderBookDB_;
    std::unique_ptr<PathRequestManager> pathRequestManager_;
    std::unique_ptr<LedgerMaster> ledgerMaster_;
    std::unique_ptr<LedgerCleaner> ledgerCleaner_;
    std::unique_ptr<InboundLedgers> inboundLedgers_;
    std::unique_ptr<InboundTransactions> inboundTransactions_;
    std::unique_ptr<LedgerReplayer> ledgerReplayer_;
    TaggedCache<UInt256, AcceptedLedger> acceptedLedgerCache_;
    std::unique_ptr<NetworkOPs> networkOPs_;
    std::unique_ptr<Cluster> cluster_;
    std::unique_ptr<PeerReservationTable> peerReservations_;
    std::unique_ptr<ManifestCache> validatorManifests_;
    std::unique_ptr<ManifestCache> publisherManifests_;
    std::unique_ptr<ValidatorList> validators_;
    std::unique_ptr<ValidatorSite> validatorSites_;
    std::unique_ptr<ServerHandler> serverHandler_;
    std::unique_ptr<AmendmentTable> amendmentTable_;
    std::unique_ptr<LoadFeeTrack> feeTrack_;
    std::unique_ptr<HashRouter> hashRouter_;
    RCLValidations validations_;
    std::unique_ptr<LoadManager> loadManager_;
    std::unique_ptr<TxQ> txQ_;
    ClosureCounter<void, boost::system::error_code const&> waitHandlerCounter_;
    boost::asio::steady_timer sweepTimer_;
    boost::asio::steady_timer entropyTimer_;

    std::optional<SQLiteDatabase> relationalDatabase_;
    std::unique_ptr<DatabaseCon> walletDB_;
    std::unique_ptr<Overlay> overlay_;
    std::optional<UInt256> trapTxID_;

    boost::asio::signal_set signals_;

    std::atomic_flag isTimeToStop;

    std::atomic<bool> checkSigs_;

    std::unique_ptr<ResolverAsio> resolver_;

    IOLatencySampler io_latency_sampler_;

    std::unique_ptr<GRPCServer> grpcServer_;
    // NOLINTEND(readability-identifier-naming)

    //--------------------------------------------------------------------------

    static std::size_t
    numberOfThreads(Config const& config)
    {
#if XRPL_SINGLE_IO_SERVICE_THREAD
        return 1;
#else

        if (config.ioWorkers > 0)
            return config.ioWorkers;

        auto const cores = std::thread::hardware_concurrency();

        // Use a single thread when running on under-provisioned systems
        // or if we are configured to use minimal resources.
        if ((cores == 1) || ((config.nodeSize == 0) && (cores == 2)))
            return 1;

        // Otherwise, prefer six threads.
        return 6;
#endif
    }

    //--------------------------------------------------------------------------

    ApplicationImp(
        std::unique_ptr<Config> config,
        std::unique_ptr<Logs> logs,
        std::unique_ptr<TimeKeeper> timeKeeper,
        std::pair<PublicKey, SecretKey> const& resolvedIdentity)
        : BasicApp(numberOfThreads(*config))
        , config_(std::move(config))
        , logs_(std::move(logs))
        , timeKeeper_(std::move(timeKeeper))
        , instanceCookie_(1 + randInt(cryptoPrng(), std::numeric_limits<std::uint64_t>::max() - 1))
        , journal_(logs_->journal("Application"))
        // PerfLog must be started before any other threads are launched.
        , perfLog_(
              perf::makePerfLog(
                  perf::setupPerfLog(config_->section(Sections::kPerf), config_->configDir),
                  *this,
                  rpc::getHandlerNames(),
                  logs_->journal("PerfLog"),
                  [this] { signalStop("PerfLog"); }))
        , nodeIdentity_(resolvedIdentity)
        // Telemetry publishes the MeterProvider on construction, so it must
        // precede collectorManager_ below and every subsystem that creates an
        // instrument. Its resource is immutable, so the instance id has to be
        // supplied now, from the identity resolved above.
        , telemetry_(
              telemetry::makeTelemetry(
                  telemetry::makeTelemetrySetup(
                      config_->section(Sections::kTelemetry),
                      toBase58(TokenType::NodePublic, nodeIdentity_.first),
                      build_info::getVersionString(),
                      config_->networkId),
                  logs_->journal("Telemetry")))
        // Built here, not in setup(), for two reasons: getMetricsRegistry() is
        // read from job-queue and io threads that are already running, and the
        // constructor creates every synchronous instrument, which must happen
        // before any subsystem below can record one.
        , metricsRegistry_(
              std::make_unique<telemetry::MetricsRegistry>(
                  telemetry_->isEnabled(),
                  logs_->journal("MetricsRegistry"),
                  makeMetricsRegistryOptions(
                      *config_,
                      toBase58(TokenType::NodePublic, nodeIdentity_.first))))
        // Registers nothing until startAsyncGauges(), so building it here
        // costs nothing and keeps the member non-null for the whole lifetime.
        // That is what lets the shutdown path call it unconditionally.
        , metricGauges_(
              std::make_unique<telemetry::AppMetricGauges>(
                  *metricsRegistry_,
                  *this,
                  telemetry::nodeStoreBackendName(config_->section(Sections::kNodeDatabase)),
                  logs_->journal("MetricsRegistry")))

        , txMaster_(*this)
        , collectorManager_(makeCollectorManager(
              config_->section(Sections::kInsight),
              // Fall back to [telemetry] service_name so metrics inherit the
              // same service.name as traces when [insight] omits it. Network
              // type is derived from [network_id] via the shared telemetry
              // helper, keeping metrics and traces on one network label.
              config_->section(Sections::kTelemetry).valueOr<std::string>("service_name", ""),
              telemetry::networkTypeFromId(config_->networkId),
              // telemetry_ is declared before this member, so it is already
              // built. An OTel collector needs the meter provider that only
              // the telemetry module installs, and this lets the collector
              // warn instead of silently dropping every metric.
              telemetry_->isEnabled(),
              logs_->journal("Collector")))
        , jobQueue_(
              std::make_unique<JobQueue>(
                  [](std::unique_ptr<Config> const& config) {
                      if (config->standalone() && !config->forceMultiThread)
                          return 1;

                      if (config->workers)
                          return config->workers;

                      auto count = static_cast<int>(std::thread::hardware_concurrency());

                      // Be more aggressive about the number of threads to use
                      // for the job queue if the server is configured as
                      // "large" or "huge" if there are enough cores.
                      if (config->nodeSize >= 4 && count >= 16)
                      {
                          count = 6 + std::min(count, 8);
                      }
                      else if (config->nodeSize >= 3 && count >= 8)
                      {
                          count = 4 + std::min(count, 6);
                      }
                      else
                      {
                          count = 2 + std::min(count, 4);
                      }

                      return count;
                  }(config_),
                  collectorManager_->group("jobq"),
                  logs_->journal("JobQueue"),
                  *logs_,
                  *perfLog_))
        , nodeStoreScheduler_(*jobQueue_)
        , shaMapStore_(makeSHAMapStore(*this, nodeStoreScheduler_, logs_->journal("SHAMapStore")))
        , tempNodeCache_(
              "NodeCache",
              16384,
              std::chrono::seconds{90},
              stopwatch(),
              logs_->journal("TaggedCache"))
        , cachedSLEs_(
              "Cached_SLEs",
              0,
              std::chrono::minutes(1),
              stopwatch(),
              logs_->journal("CachedSLEs"))
        , networkIDService_(std::make_unique<NetworkIDServiceImpl>(config_->networkId))
        , validatorKeys_(*config_, journal_)
        , resourceManager_(
              resource::makeManager(collectorManager_->collector(), logs_->journal("Resource")))
        , nodeStore_(shaMapStore_->makeNodeStore(
              config_->prefetchWorkers > 0 ? config_->prefetchWorkers : 4))
        , nodeFamily_(*this, *collectorManager_)
        , orderBookDB_(makeOrderBookDb(
              *this,
              {.pathSearchMax = config_->pathSearchMax, .standalone = config_->standalone()}))
        , pathRequestManager_(
              std::make_unique<PathRequestManager>(
                  *this,
                  logs_->journal("PathRequest"),
                  collectorManager_->collector()))
        , ledgerMaster_(
              std::make_unique<LedgerMaster>(
                  *this,
                  stopwatch(),
                  collectorManager_->collector(),
                  logs_->journal("LedgerMaster")))
        , ledgerCleaner_(makeLedgerCleaner(*this, logs_->journal("LedgerCleaner")))

        // VFALCO NOTE must come before NetworkOPs to prevent a crash due
        //             to dependencies in the destructor.
        //
        , inboundLedgers_(makeInboundLedgers(*this, stopwatch(), collectorManager_->collector()))
        , inboundTransactions_(makeInboundTransactions(
              *this,
              collectorManager_->collector(),
              [this](std::shared_ptr<SHAMap> const& set, bool fromAcquire) {
                  gotTXSet(set, fromAcquire);
              }))
        , ledgerReplayer_(
              std::make_unique<LedgerReplayer>(*this, *inboundLedgers_, makePeerSetBuilder(*this)))
        , acceptedLedgerCache_(
              "AcceptedLedger",
              4,
              std::chrono::minutes{1},
              stopwatch(),
              logs_->journal("TaggedCache"))
        , networkOPs_(makeNetworkOPs(
              *this,
              stopwatch(),
              config_->standalone(),
              config_->networkQuorum,
              config_->startValid,
              *jobQueue_,
              *ledgerMaster_,
              validatorKeys_,
              getIoContext(),
              logs_->journal("NetworkOPs"),
              collectorManager_->collector()))
        , cluster_(std::make_unique<Cluster>(logs_->journal("Overlay")))
        , peerReservations_(
              std::make_unique<PeerReservationTable>(logs_->journal("PeerReservationTable")))
        , validatorManifests_(
              std::make_unique<ManifestCache>(
                  logs_->journal("ManifestCache"),
                  untrustedManifestCount(config_->maxUntrustedCount)))
        , publisherManifests_(
              std::make_unique<ManifestCache>(
                  logs_->journal("ManifestCache"),
                  untrustedManifestCount(config_->maxUntrustedCount)))
        , validators_(
              std::make_unique<ValidatorList>(
                  *validatorManifests_,
                  *publisherManifests_,
                  *timeKeeper_,
                  config_->legacy("database_path"),
                  logs_->journal("ValidatorList"),
                  config_->validationQuorum))
        , validatorSites_(std::make_unique<ValidatorSite>(*this))
        , serverHandler_(makeServerHandler(
              *this,
              getIoContext(),
              *jobQueue_,
              *networkOPs_,
              *resourceManager_,
              *collectorManager_))
        , feeTrack_(std::make_unique<LoadFeeTrack>(logs_->journal("LoadManager")))
        , hashRouter_(std::make_unique<HashRouter>(setupHashRouter(*config_), stopwatch()))
        , validations_(ValidationParms(), stopwatch(), *this, logs_->journal("Validations"))
        , loadManager_(makeLoadManager(*this, logs_->journal("LoadManager")))
        , txQ_(std::make_unique<TxQ>(setupTxQ(*config_), logs_->journal("TxQ")))
        , sweepTimer_(getIoContext())
        , entropyTimer_(getIoContext())
        , signals_(getIoContext())
        , checkSigs_(true)
        , resolver_(ResolverAsio::make(getIoContext(), logs_->journal("Resolver")))
        , io_latency_sampler_(
              collectorManager_->collector()->makeEvent("ios_latency"),
              logs_->journal("Application"),
              std::chrono::milliseconds(100),
              getIoContext())
        , grpcServer_(std::make_unique<GRPCServer>(*this))
    {
        initAccountIdCache(config_->getValueFor(SizedItem::AccountIdCacheSize));

        add(resourceManager_.get());

        //
        // VFALCO - READ THIS!
        //
        //  Do not start threads, open sockets, or do any sort of "real work"
        //  inside the constructor. Put it in start instead. Or if you must,
        //  put it in setup (but everything in setup should be moved to start
        //  anyway.
        //
        //  The reason is that the unit tests require an Application object to
        //  be created. But we don't actually start all the threads, sockets,
        //  and services when running the unit tests. Therefore anything which
        //  needs to be stopped will not get stopped correctly if it is
        //  started in this constructor.
        //

        add(ledgerCleaner_.get());
    }

    /**
     * Stop both observers and stop telemetry before the members are destroyed.
     *
     * The insight collector and the metrics registry each own a reader thread
     * whose callbacks read the services member destruction is about to tear
     * down. Both are declared early, so reverse-order destruction would take
     * them down last.
     *
     * run() does all of this on the normal path; this covers the paths that
     * never reach it -- every `return false` in setup(), and the unit tests.
     * Every call here is idempotent.
     */
    ~ApplicationImp() override
    {
        // Each step is isolated, so a throw from one still leaves the others to
        // run. Skipping stopMetricsRegistry() would be the costly one: nothing
        // would join the OTel reader thread until ~MetricsRegistry(), and
        // metricGauges_ is destroyed before that, so the callbacks' instrument
        // handles would go away while the thread was still sampling them.
        //
        // A shutdown diagnostic must never terminate the process, and a
        // destructor is implicitly noexcept, so nothing may escape.
        auto const stopStep = [this](std::string_view name, auto&& step) noexcept {
            try
            {
                step();
            }
            catch (std::exception const& e)
            {
                JLOG(journal_.error()) << "Error stopping " << name << ": " << e.what();
            }
            catch (...)
            {
                // The callees reach third-party SDK code, which may throw
                // something outside std::exception.
                JLOG(journal_.error()) << "Error stopping " << name << ": unknown exception";
            }
        };

        // Both observers stop before telemetry, which they export through.
        stopStep("collector", [this] { collectorManager_->collector()->onCollectionStopping(); });
        stopStep("metrics registry", [this] { stopMetricsRegistry(); });
        stopStep("telemetry", [this] { telemetry_->stop(); });
    }

    //--------------------------------------------------------------------------

    bool
    setup(boost::program_options::variables_map const& cmdline) override;
    void
    start(bool withTimers) override;
    void
    run() override;
    void
    signalStop(std::string const& msg) override;
    bool
    checkSigs() const override;
    void
    checkSigs(bool) override;
    bool
    isStopping() const override;
    int
    fdRequired() const override;

    //--------------------------------------------------------------------------

    std::uint64_t
    instanceID() const override
    {
        return instanceCookie_;
    }

    Logs&
    getLogs() override
    {
        return *logs_;
    }

    Config&
    config() override
    {
        return *config_;
    }

    CollectorManager&
    getCollectorManager() override
    {
        return *collectorManager_;
    }

    Family&
    getNodeFamily() override
    {
        return nodeFamily_;
    }

    TimeKeeper&
    getTimeKeeper() override
    {
        return *timeKeeper_;
    }

    JobQueue&
    getJobQueue() override
    {
        return *jobQueue_;
    }

    std::pair<PublicKey, SecretKey> const&
    nodeIdentity() override
    {
        return nodeIdentity_;
    }

    std::optional<PublicKey const>
    getValidationPublicKey() const override
    {
        if (!validatorKeys_.keys)
            return {};

        return validatorKeys_.keys->publicKey;
    }

    NetworkOPs&
    getOPs() override
    {
        return *networkOPs_;
    }

    ServerHandler&
    getServerHandler() override
    {
        XRPL_ASSERT(
            serverHandler_,
            "xrpl::ApplicationImp::getServerHandler : non-null server "
            "handle");
        return *serverHandler_;
    }

    boost::asio::io_context&
    getIOContext() override
    {
        return getIoContext();
    }

    std::chrono::milliseconds
    getIOLatency() override
    {
        return io_latency_sampler_.get();
    }

    LedgerMaster&
    getLedgerMaster() override
    {
        return *ledgerMaster_;
    }

    LedgerCleaner&
    getLedgerCleaner() override
    {
        return *ledgerCleaner_;
    }

    LedgerReplayer&
    getLedgerReplayer() override
    {
        return *ledgerReplayer_;
    }

    InboundLedgers&
    getInboundLedgers() override
    {
        return *inboundLedgers_;
    }

    InboundTransactions&
    getInboundTransactions() override
    {
        return *inboundTransactions_;
    }

    TaggedCache<UInt256, AcceptedLedger>&
    getAcceptedLedgerCache() override
    {
        return acceptedLedgerCache_;
    }

    void
    gotTXSet(std::shared_ptr<SHAMap> const& set, bool fromAcquire) const
    {
        if (set)
            networkOPs_->mapComplete(set, fromAcquire);
    }

    TransactionMaster&
    getMasterTransaction() override
    {
        return txMaster_;
    }

    perf::PerfLog&
    getPerfLog() override
    {
        return *perfLog_;
    }

    telemetry::Telemetry&
    getTelemetry() override
    {
        return *telemetry_;
    }

    telemetry::MetricsRegistry*
    getMetricsRegistry() override
    {
        return metricsRegistry_.get();
    }

    NodeCache&
    getTempNodeCache() override
    {
        return tempNodeCache_;
    }

    node_store::Database&
    getNodeStore() override
    {
        return *nodeStore_;
    }

    Application::MutexType&
    getMasterMutex() override
    {
        return masterMutex_;
    }

    LoadManager&
    getLoadManager() override
    {
        return *loadManager_;
    }

    resource::Manager&
    getResourceManager() override
    {
        return *resourceManager_;
    }

    OrderBookDB&
    getOrderBookDB() override
    {
        return *orderBookDB_;
    }

    PathRequestManager&
    getPathRequestManager() override
    {
        return *pathRequestManager_;
    }

    CachedSLEs&
    getCachedSLEs() override
    {
        return cachedSLEs_;
    }

    NetworkIDService&
    getNetworkIDService() override
    {
        return *networkIDService_;
    }

    AmendmentTable&
    getAmendmentTable() override
    {
        return *amendmentTable_;
    }

    LoadFeeTrack&
    getFeeTrack() override
    {
        return *feeTrack_;
    }

    HashRouter&
    getHashRouter() override
    {
        return *hashRouter_;
    }

    RCLValidations&
    getValidations() override
    {
        return validations_;
    }

    ValidatorList&
    getValidators() override
    {
        return *validators_;
    }

    ValidatorSite&
    getValidatorSites() override
    {
        return *validatorSites_;
    }

    ManifestCache&
    getValidatorManifests() override
    {
        return *validatorManifests_;
    }

    ManifestCache&
    getPublisherManifests() override
    {
        return *publisherManifests_;
    }

    Cluster&
    getCluster() override
    {
        return *cluster_;
    }

    PeerReservationTable&
    getPeerReservations() override
    {
        return *peerReservations_;
    }

    SHAMapStore&
    getSHAMapStore() override
    {
        return *shaMapStore_;
    }

    PendingSaves&
    getPendingSaves() override
    {
        return pendingSaves_;
    }

    AcquireStats&
    getAcquireStats() override
    {
        return acquireStats_;
    }

    OpenLedger&
    getOpenLedger() override
    {
        return *openLedger_;  // NOLINT(bugprone-unchecked-optional-access) emplaced during
                              // initialization before any caller
    }

    OpenLedger const&
    getOpenLedger() const override
    {
        return *openLedger_;  // NOLINT(bugprone-unchecked-optional-access) emplaced during
                              // initialization before any caller
    }

    Overlay&
    getOverlay() override
    {
        XRPL_ASSERT(overlay_, "xrpl::ApplicationImp::overlay : non-null overlay");
        return *overlay_;  // NOLINT(bugprone-unchecked-optional-access) assert above
    }

    TxQ&
    getTxQ() override
    {
        XRPL_ASSERT(txQ_, "xrpl::ApplicationImp::getTxQ : non-null transaction queue");
        return *txQ_;  // NOLINT(bugprone-unchecked-optional-access) assert above
    }

    RelationalDatabase&
    getRelationalDatabase() override
    {
        XRPL_ASSERT(
            relationalDatabase_,
            "xrpl::ApplicationImp::getRelationalDatabase : non-null relational database");
        return *relationalDatabase_;  // NOLINT(bugprone-unchecked-optional-access) assert above
    }

    DatabaseCon&
    getWalletDB() override
    {
        XRPL_ASSERT(walletDB_, "xrpl::ApplicationImp::getWalletDB : non-null wallet database");
        return *walletDB_;
    }

    bool
    serverOkay(std::string& reason) override;

    beast::Journal
    getJournal(std::string const& name) override;

    //--------------------------------------------------------------------------

    bool
    initRelationalDatabase()
    {
        XRPL_ASSERT(
            walletDB_.get() == nullptr,
            "xrpl::ApplicationImp::initRelationalDatabase : null wallet "
            "database");

        try
        {
            relationalDatabase_.emplace(setupRelationalDatabase(*this, *config_, *jobQueue_));

            // wallet database
            auto setup = setupDatabaseCon(*config_, journal_);
            setup.useGlobalPragma = false;

            walletDB_ = makeWalletDB(setup, journal_);
        }
        catch (std::exception const& e)
        {
            JLOG(journal_.fatal()) << "Failed to initialize SQL databases: " << e.what();
            return false;
        }

        return true;
    }

    bool
    initNodeStore() const
    {
        if (config_->doImport)
        {
            auto const j = logs_->journal("NodeObject");
            node_store::DummyScheduler dummyScheduler;
            std::unique_ptr<node_store::Database> source =
                node_store::Manager::instance().makeDatabase(
                    megabytes(config_->getValueFor(SizedItem::BurstSize, std::nullopt)),
                    dummyScheduler,
                    0,
                    config_->section(Sections::kImportNodeDatabase),
                    j);

            JLOG(j.warn()) << "Starting node import from '" << source->getName() << "' to '"
                           << nodeStore_->getName() << "'.";

            using namespace std::chrono;
            auto const start = steady_clock::now();

            nodeStore_->importDatabase(*source);

            auto const elapsed = duration_cast<seconds>(steady_clock::now() - start);
            JLOG(j.warn()) << "Node import from '" << source->getName() << "' took "
                           << elapsed.count() << " seconds.";
        }

        return true;
    }

    //--------------------------------------------------------------------------
    //
    // PropertyStream
    //

    void
    onWrite(beast::PropertyStream::Map& stream) override
    {
    }

    //--------------------------------------------------------------------------

    void
    setSweepTimer()
    {
        // Only start the timer if waitHandlerCounter_ is not yet joined.
        if (auto optionalCountedHandler =
                waitHandlerCounter_.wrap([this](boost::system::error_code const& e) {
                    if (e.value() == boost::system::errc::success)
                    {
                        jobQueue_->addJob(JtSweep, "sweep", [this] { doSweep(); });
                    }
                    // Recover as best we can if an unexpected error occurs.
                    if (e.value() != boost::system::errc::success &&
                        e.value() != boost::asio::error::operation_aborted)
                    {
                        // Try again later and hope for the best.
                        JLOG(journal_.error())
                            << "Sweep timer got error '" << e.message() << "'.  Restarting timer.";
                        setSweepTimer();
                    }
                }))
        {
            using namespace std::chrono;
            sweepTimer_.expires_after(
                seconds{config_->sweepInterval.value_or(
                    config_->getValueFor(SizedItem::SweepInterval))});
            sweepTimer_.async_wait(std::move(*optionalCountedHandler));
        }
    }

    void
    setEntropyTimer()
    {
        // Only start the timer if waitHandlerCounter_ is not yet joined.
        if (auto optionalCountedHandler =
                waitHandlerCounter_.wrap([this](boost::system::error_code const& e) {
                    if (e.value() == boost::system::errc::success)
                    {
                        cryptoPrng().mixEntropy();
                        setEntropyTimer();
                    }
                    // Recover as best we can if an unexpected error occurs.
                    if (e.value() != boost::system::errc::success &&
                        e.value() != boost::asio::error::operation_aborted)
                    {
                        // Try again later and hope for the best.
                        JLOG(journal_.error()) << "Entropy timer got error '" << e.message()
                                               << "'.  Restarting timer.";
                        setEntropyTimer();
                    }
                }))
        {
            using namespace std::chrono_literals;
            entropyTimer_.expires_after(5min);
            entropyTimer_.async_wait(std::move(*optionalCountedHandler));
        }
    }

    void
    doSweep()
    {
        XRPL_ASSERT(
            relationalDatabase_, "xrpl::ApplicationImp::doSweep : non-null relational database");
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) assert above
        if (!config_->standalone() && !relationalDatabase_->transactionDbHasSpace(*config_))
        {
            signalStop("Out of transaction DB space");
        }

        // VFALCO NOTE Does the order of calls matter?
        // VFALCO TODO fix the dependency inversion using an observer,
        //         have listeners register for "onSweep ()" notification.

        {
            std::shared_ptr<FullBelowCache const> const fullBelowCache =
                nodeFamily_.getFullBelowCache();

            std::shared_ptr<TreeNodeCache const> const treeNodeCache =
                nodeFamily_.getTreeNodeCache();

            std::size_t const oldFullBelowSize = fullBelowCache->size();
            std::size_t const oldTreeNodeSize = treeNodeCache->size();

            nodeFamily_.sweep();

            JLOG(journal_.debug())
                << "NodeFamily::FullBelowCache sweep.  Size before: " << oldFullBelowSize
                << "; size after: " << fullBelowCache->size();

            JLOG(journal_.debug())
                << "NodeFamily::TreeNodeCache sweep.  Size before: " << oldTreeNodeSize
                << "; size after: " << treeNodeCache->size();
        }
        {
            TaggedCache<UInt256, Transaction> const& masterTxCache =
                getMasterTransaction().getCache();

            std::size_t const oldMasterTxSize = masterTxCache.size();

            getMasterTransaction().sweep();

            JLOG(journal_.debug()) << "MasterTransaction sweep.  Size before: " << oldMasterTxSize
                                   << "; size after: " << masterTxCache.size();
        }
        {
            // Sweep NodeStore database cache(s), if enabled.
            getNodeStore().sweep();
        }
        {
            std::size_t const oldLedgerMasterCacheSize = getLedgerMaster().getFetchPackCacheSize();

            getLedgerMaster().sweep();

            JLOG(journal_.debug())
                << "LedgerMaster sweep.  Size before: " << oldLedgerMasterCacheSize
                << "; size after: " << getLedgerMaster().getFetchPackCacheSize();
        }
        {
            // NodeCache == TaggedCache<SHAMapHash, Blob>
            std::size_t const oldTempNodeCacheSize = getTempNodeCache().size();

            getTempNodeCache().sweep();

            JLOG(journal_.debug()) << "TempNodeCache sweep.  Size before: " << oldTempNodeCacheSize
                                   << "; size after: " << getTempNodeCache().size();
        }
        {
            std::size_t const oldCurrentCacheSize = getValidations().sizeOfCurrentCache();
            std::size_t const oldSizeSeqEnforcesSize = getValidations().sizeOfSeqEnforcersCache();
            std::size_t const oldByLedgerSize = getValidations().sizeOfByLedgerCache();
            std::size_t const oldBySequenceSize = getValidations().sizeOfBySequenceCache();

            getValidations().expire(journal_);

            JLOG(journal_.debug())
                << "Validations Current expire.  Size before: " << oldCurrentCacheSize
                << "; size after: " << getValidations().sizeOfCurrentCache();

            JLOG(journal_.debug())
                << "Validations SeqEnforcer expire.  Size before: " << oldSizeSeqEnforcesSize
                << "; size after: " << getValidations().sizeOfSeqEnforcersCache();

            JLOG(journal_.debug())
                << "Validations ByLedger expire.  Size before: " << oldByLedgerSize
                << "; size after: " << getValidations().sizeOfByLedgerCache();

            JLOG(journal_.debug())
                << "Validations BySequence expire.  Size before: " << oldBySequenceSize
                << "; size after: " << getValidations().sizeOfBySequenceCache();
        }
        {
            std::size_t const oldInboundLedgersSize = getInboundLedgers().cacheSize();

            getInboundLedgers().sweep();

            JLOG(journal_.debug())
                << "InboundLedgers sweep.  Size before: " << oldInboundLedgersSize
                << "; size after: " << getInboundLedgers().cacheSize();
        }
        {
            size_t const oldTasksSize = getLedgerReplayer().tasksSize();
            size_t const oldDeltasSize = getLedgerReplayer().deltasSize();
            size_t const oldSkipListsSize = getLedgerReplayer().skipListsSize();

            getLedgerReplayer().sweep();

            JLOG(journal_.debug()) << "LedgerReplayer tasks sweep.  Size before: " << oldTasksSize
                                   << "; size after: " << getLedgerReplayer().tasksSize();

            JLOG(journal_.debug()) << "LedgerReplayer deltas sweep.  Size before: " << oldDeltasSize
                                   << "; size after: " << getLedgerReplayer().deltasSize();

            JLOG(journal_.debug())
                << "LedgerReplayer skipLists sweep.  Size before: " << oldSkipListsSize
                << "; size after: " << getLedgerReplayer().skipListsSize();
        }
        {
            std::size_t const oldAcceptedLedgerSize = acceptedLedgerCache_.size();

            acceptedLedgerCache_.sweep();

            JLOG(journal_.debug())
                << "AcceptedLedgerCache sweep.  Size before: " << oldAcceptedLedgerSize
                << "; size after: " << acceptedLedgerCache_.size();
        }
        {
            std::size_t const oldCachedSLEsSize = cachedSLEs_.size();

            cachedSLEs_.sweep();

            JLOG(journal_.debug()) << "CachedSLEs sweep.  Size before: " << oldCachedSLEsSize
                                   << "; size after: " << cachedSLEs_.size();
        }

        trimHeapAndRecord();

        // Set timer to do another sweep later.
        setSweepTimer();
    }

    /**
     * Return free heap pages to the OS at the end of a sweep, and record what
     * that cost.
     *
     * Kept separate from doSweep() so the metric emit site is one small unit
     * rather than a further three statements on an already-long function.
     *
     * Why this is instrumented: `malloc_trim` runs after EVERY cache sweep, and
     * its cost scales with the resident heap, so a node with a large existing
     * database pays a per-sweep penalty a fresh one does not -- the leading
     * explanation for "an existing database syncs slower than an empty one" on
     * glibc. This is the only site that reads mallocTrim()'s report, so it is
     * the only place that cost can be made visible.
     *
     *      doSweep()  ->  trimHeapAndRecord()  ->  mallocTrim()
     *                            |                      |
     *                            |            MallocTrimReport (duration,
     *                            |            minor faults, RSS before/after)
     *                            v
     *                     3 OTel instruments
     *
     * Cost: one histogram Record and two counter Adds per sweep, at a cadence
     * of SizedItem::SweepInterval (10-120 s), so this is free.
     *
     * @note The minor-fault count covers the trim call only. It cannot show the
     *       faults taken later, as the caches refill and touch the pages the
     *       trim handed back -- see the runbook branch for how to read it.
     */
    // Not const: with telemetry enabled the metric macros below call
    // getMetricsRegistry() on *this, which is non-const (ServiceRegistry.h).
    // Only the compiled-out build makes this look like a const method.
    void
    trimHeapAndRecord()  // NOLINT(readability-make-member-function-const)
    {
        MallocTrimReport const report = mallocTrim("doSweep", journal_);

        // Nothing was measured: not Linux/glibc, so there is no trim to report
        // and a zero would falsely claim a free one.
        if (!report.supported)
            return;

        if (report.durationUs.count() >= 0)
        {
            XRPL_METRIC_HISTOGRAM_RECORD(
                *this,
                telemetry::metric::sweepMallocTrimUs,
                "Duration of the malloc_trim call ending each cache sweep (microseconds)",
                report.durationUs.count());
        }

        if (report.minfltDelta > 0)
        {
            XRPL_METRIC_COUNTER_ADD(
                *this,
                telemetry::metric::sweepMallocTrimMinorFaultsTotal,
                telemetry::sweepMallocTrimMinorFaultsTotalDesc,
                static_cast<std::uint64_t>(report.minfltDelta));
        }

        // deltaKB() is after-minus-before, so a successful trim is NEGATIVE.
        // Publish the reclaimed amount as a positive cumulative total and drop
        // the case where RSS grew across the call (another thread allocating
        // faster than the trim released): a counter cannot go down, and "grew"
        // is not a reclaim of a negative size.
        if (auto const deltaKB = report.deltaKB(); deltaKB < 0)
        {
            XRPL_METRIC_COUNTER_ADD(
                *this,
                telemetry::metric::sweepMallocTrimReclaimedKbTotal,
                telemetry::sweepMallocTrimReclaimedKbTotalDesc,
                static_cast<std::uint64_t>(-deltaKB));
        }
    }

    LedgerIndex
    getMaxDisallowedLedger() override
    {
        return maxDisallowedLedger_;
    }

    std::optional<UInt256> const&
    getTrapTxID() const override
    {
        return trapTxID_;
    }

    size_t
    getNumberOfThreads() const override
    {
        return BasicApp::getNumberOfThreads();
    }

private:
    // For a newly-started validator, this is the greatest persisted ledger
    // and new validations must be greater than this.
    std::atomic<LedgerIndex> maxDisallowedLedger_{0};

    void
    startGenesisLedger();

    /**
     * Start the tracing pipeline.
     *
     * Called once from setup(), after the node identity is known and before
     * beginConsensus() emits the first spans. SpanGuard drops a span whenever
     * the global Telemetry instance is not yet live, so this cannot wait for
     * start().
     *
     * The metrics pipeline is not started here: metricsRegistry_'s constructor
     * built it, so its instruments exist before any subsystem does.
     *
     * @pre nodeIdentity_ is populated, so setServiceInstanceId() has already
     * supplied the tracer's service.instance.id.
     */
    void
    startTelemetry() const;

    /**
     * Register the pull-model observable instruments. Second telemetry phase.
     *
     * Called once from setup(), immediately after overlay_ is constructed.
     * Registering an observable instrument arms the metrics reader thread to
     * invoke its callback, and those callbacks read application services —
     * getOverlay() asserts overlay_ is non-null, and an assert is not caught
     * by the callbacks' own try/catch — so this cannot run at construction.
     *
     * @pre Every service the callbacks read is constructed. overlay_ is the
     * binding one: the rest (networkOPs_, ledgerMaster_, openLedger_, txQ_,
     * nodeStore_, nodeFamily_, validators_, acceptedLedgerCache_,
     * cachedSLEs_, acquireStats_, timeKeeper_, relationalDatabase_,
     * inboundLedgers_, feeTrack_) are built earlier in setup(). See
     * AppMetricGauges::startAsyncGauges() for the full list.
     */
    void
    startTelemetryGauges() const;

    /**
     * Detach the gauge callbacks, then stop the metrics pipeline and join its
     * reader thread. Idempotent. Called from run() before any observed
     * service stops, and again from ~ApplicationImp for the paths that never
     * reach run().
     */
    void
    stopMetricsRegistry() const;

    std::shared_ptr<Ledger>
    getLastFullLedger();

    std::shared_ptr<Ledger>
    loadLedgerFromFile(std::string const& ledgerID);

    bool
    loadOldLedger(
        std::string const& ledgerID,
        bool replay,
        bool isFilename,
        std::optional<UInt256> trapTxID);

    void
    setMaxDisallowedLedger();

    Application&
    getApp() override
    {
        return *this;
    }
};

//------------------------------------------------------------------------------

// TODO Break this up into smaller, more digestible initialization segments.
bool
ApplicationImp::setup(boost::program_options::variables_map const& cmdline)
{
    // We want to intercept CTRL-C and the standard termination signal SIGTERM
    // and terminate the process. This handler will NEVER be invoked twice.
    //
    // Note that async_wait is "one-shot": for each call, the handler will be
    // invoked exactly once, either when one of the registered signals in the
    // signal set occurs or the signal set is cancelled. Subsequent signals are
    // effectively ignored (technically, they are queued up, waiting for a call
    // to async_wait).
    signals_.add(SIGINT);
    signals_.add(SIGTERM);
    signals_.async_wait([this](boost::system::error_code const& ec, int signum) {
        // Indicates the signal handler has been aborted; do nothing
        if (ec == boost::asio::error::operation_aborted)
            return;

        JLOG(journal_.info()) << "Received signal " << signum;

        if (signum == SIGTERM || signum == SIGINT)
            signalStop("Signal: " + to_string(signum));
    });

    auto const debugLog = config_->getDebugLogFile();

    if (!debugLog.empty())
    {
        // Let debug messages go to the file but only WARNING or higher to
        // regular output (unless verbose)

        if (!logs_->open(debugLog))
            std::cerr << "Can't open log file " << debugLog << '\n';

        using beast::Severity;
        if (logs_->threshold() > Severity::Debug)
            logs_->threshold(Severity::Debug);
    }

    JLOG(journal_.info()) << "Process starting: " << build_info::getFullVersionString()
                          << ", Instance Cookie: " << instanceCookie_;

    // Log the resolved manifest counts, whether configured or defaulted, so a
    // shared log shows what the server is running without needing its config.
    JLOG(journal_.warn()) << "Manifest counts: max_untrusted_count "
                          << untrustedManifestCount(config_->maxUntrustedCount)
                          << (config_->maxUntrustedCount ? " (configured)" : " (default)")
                          << ", max_trusted_count "
                          << trustedManifestCount(config_->maxTrustedCount)
                          << (config_->maxTrustedCount ? " (configured)" : " (default)");

    if (numberOfThreads(*config_) < 2)
    {
        JLOG(journal_.warn()) << "Limited to a single I/O service thread by "
                                 "system configuration.";
    }

    // Optionally turn off logging to console.
    logs_->silent(config_->silent());

    if (!initRelationalDatabase() || !initNodeStore())
        return false;

    if (!peerReservations_->load(getWalletDB()))
    {
        JLOG(journal_.fatal()) << "Cannot find peer reservations!";
        return false;
    }

    // Persist the identity resolved before construction, or adopt the one the
    // wallet already holds. Telemetry is already reporting the resolved key.
    nodeIdentity_ = getNodeIdentity(*this, cmdline, nodeIdentity_);

    // The metrics resource was fixed at construction, but the tracer resource is
    // built by start() below, so the stored key still reaches spans if it
    // differs from the resolved one. Treat an empty configured value as absent,
    // matching makeMetricsRegistryOptions() and makeTelemetrySetup(), so the
    // trace side does not keep an empty instance id while the metrics side
    // holds the node key.
    if (config_->section(Sections::kTelemetry)
            .valueOr<std::string>("service_instance_id", "")
            .empty())
        telemetry_->setServiceInstanceId(toBase58(TokenType::NodePublic, nodeIdentity_.first));

    // xrpl.node.id always carries the node public key. Unlike
    // service_instance_id it is not configurable, so traces and metrics keep a
    // stable per-node key whatever [telemetry] says.
    telemetry_->setNodeId(toBase58(TokenType::NodePublic, nodeIdentity_.first));

    // Start tracing here, not in start(). Spans are emitted during the rest of
    // setup() — the first consensus round in beginConsensus() below — and are
    // dropped unless the global Telemetry instance is already live.
    //
    // The position is bounded on both sides:
    //  - After initRelationalDatabase(): the wallet DB must exist for the node
    //    identity above, and a DB failure aborts setup(), so starting earlier
    //    would export a partial trace stream for a run that never comes up.
    //  - Before beginConsensus(): that call emits the first consensus spans.
    //
    // Metrics need nothing here: metricsRegistry_'s constructor built the
    // pipeline and the synchronous instruments before any subsystem existed.
    // Only the observable instruments wait for their subsystems; they are
    // registered by startTelemetryGauges() once overlay_ exists.
    startTelemetry();

    // Create the get-object refusal counter at 0 for each reason. Refusals come
    // from peers, and no peer can connect before overlay_ is built, further
    // down, so this precedes every refusal.
    telemetry::preRegisterGetObjectCounters(*this);

    if (validatorKeys_.keys)
        setMaxDisallowedLedger();

    // Create the closed-domain call-site counters at 0 on every label set. An
    // event after the first export then has an earlier sample to be counted
    // against; one before that export still reads as 0. This must come before
    // anything can record, and the ledger start below already can: outside
    // standalone mode, switchLCL() calls checkAccept(), which counts quorum
    // shortfalls. It reads only metricsRegistry_ and networkOPs_, both built
    // in the constructor.
    telemetry::preRegisterMacroCounters(*this);

    // Configure the amendments the server supports
    {
        auto const supported = [] {
            auto const& amendments = detail::supportedAmendments();
            std::vector<AmendmentTable::FeatureInfo> supported;
            supported.reserve(amendments.size());
            for (auto const& [a, vote] : amendments)
            {
                auto const f = xrpl::getRegisteredFeature(a);
                XRPL_ASSERT(f, "xrpl::ApplicationImp::setup : registered feature");
                if (f)
                    supported.emplace_back(a, *f, vote);
            }
            return supported;
        }();
        Section const& downVoted = config_->section(Sections::kVetoAmendments);

        Section const& upVoted = config_->section(Sections::kAmendments);

        amendmentTable_ = makeAmendmentTable(
            *this,
            config().amendmentMajorityTime,
            supported,
            upVoted,
            downVoted,
            logs_->journal("Amendments"));
    }

    Pathfinder::initPathTable();

    auto const startUp = config_->startUp;
    JLOG(journal_.debug()) << "startUp: " << startUp;
    if (startUp == StartUpType::Fresh)
    {
        JLOG(journal_.info()) << "Starting new Ledger";

        startGenesisLedger();
    }
    else if (
        startUp == StartUpType::Load || startUp == StartUpType::LoadFile ||
        startUp == StartUpType::Replay)
    {
        JLOG(journal_.info()) << "Loading specified Ledger";

        if (!loadOldLedger(
                config_->startLedger,
                startUp == StartUpType::Replay,
                startUp == StartUpType::LoadFile,
                config_->trapTxHash))
        {
            JLOG(journal_.error()) << "The specified ledger could not be loaded.";
            if (config_->fastLoad)
            {
                // Fall back to syncing from the network, such as
                // when there's no existing data.
                startGenesisLedger();
            }
            else
            {
                return false;
            }
        }
    }
    else if (startUp == StartUpType::Network)
    {
        // This should probably become the default once we have a stable
        // network.
        if (!config_->standalone())
            networkOPs_->setNeedNetworkLedger();

        startGenesisLedger();
    }
    else
    {
        startGenesisLedger();
    }

    if (auto const& forcedRange = config().forcedLedgerRangePresent)
    {
        ledgerMaster_->setLedgerRangePresent(forcedRange->first, forcedRange->second);
    }

    orderBookDB_->setup(getLedgerMaster().getCurrentLedger());

    if (!cluster_->load(config().section(Sections::kClusterNodes)))
    {
        JLOG(journal_.fatal()) << "Invalid entry in cluster configuration.";
        return false;
    }

    {
        if (validatorKeys_.configInvalid())
            return false;

        if (!validatorManifests_->load(
                getWalletDB(),
                "ValidatorManifests",
                validatorKeys_.manifest,
                config().section(Sections::kValidatorKeyRevocation).values()))
        {
            JLOG(journal_.fatal()) << "Invalid configured validator manifest.";
            return false;
        }

        publisherManifests_->load(getWalletDB(), "PublisherManifests");

        // It is possible to have a valid ValidatorKeys object without
        // setting the signingKey or masterKey. This occurs if the
        // configuration file does not have either
        // Sections::kValidatorToken or Sections::kValidationSeed section.

        // masterKey for the configuration-file specified validator keys
        std::optional<PublicKey> localSigningKey;
        if (validatorKeys_.keys)
            localSigningKey = validatorKeys_.keys->publicKey;

        // Setup trusted validators
        if (!validators_->load(
                localSigningKey,
                config().section(Sections::kValidators).values(),
                config().section(Sections::kValidatorListKeys).values(),
                config().validatorListThreshold))
        {
            JLOG(journal_.fatal()) << "Invalid entry in validator configuration.";
            return false;
        }
    }

    if (!validatorSites_->load(config().section(Sections::kValidatorListSites).values()))
    {
        JLOG(journal_.fatal()) << "Invalid entry in [" << Sections::kValidatorListSites << "]";
        return false;
    }

    // Tell the AmendmentTable who the trusted validators are.
    amendmentTable_->trustChanged(validators_->getQuorumKeys().second);

    //----------------------------------------------------------------------
    //
    // Server
    //
    //----------------------------------------------------------------------

    // VFALCO NOTE Unfortunately, in stand-alone mode some code still
    //             foolishly calls overlay(). When this is fixed we can
    //             move the instantiation inside a conditional:
    //
    //             if (!config_.standalone())
    overlay_ = makeOverlay(
        *this,
        setupOverlay(*config_, journal_),
        *serverHandler_,
        *resourceManager_,
        *resolver_,
        getIoContext(),
        *config_,
        collectorManager_->collector());
    add(*overlay_);  // add to PropertyStream

    // Register the observable instruments now that overlay_ exists — the last of
    // the services their callbacks read. Registering earlier would let the
    // metrics reader thread observe a half-built application. Two independent
    // sets: the MetricsRegistry gauges, and the insight collector's, whose
    // callbacks additionally run the hook handlers in ledgerMaster_,
    // networkOPs_, the peer finder and the job queue. Both are still before
    // beginConsensus() below, so they cover the first round.
    startTelemetryGauges();
    collectorManager_->collector()->onCollectionReady();

    // start first consensus round
    if (!networkOPs_->beginConsensus(ledgerMaster_->getClosedLedger()->header().hash, {}))
    {
        JLOG(journal_.fatal()) << "Unable to start consensus";
        return false;
    }

    {
        try
        {
            auto logStream = beast::LogStream{journal_.error()};
            auto setup = setupServerHandler(*config_, logStream);
            setup.makeContexts();
            serverHandler_->setup(setup, journal_);
            fixConfigPorts(*config_, serverHandler_->endpoints());
        }
        catch (std::exception const& e)
        {
            if (auto const stream = journal_.fatal())
            {
                stream << "Unable to setup server handler";
                if (std::strlen(e.what()) > 0)
                    stream << ": " << e.what();
            }
            return false;
        }
    }

    // Begin connecting to network.
    if (!config_->standalone())
    {
        // Should this message be here, conceptually? In theory this sort
        // of message, if displayed, should be displayed from PeerFinder.
        if (config_->peerPrivate && config_->ipsFixed.empty())
        {
            JLOG(journal_.warn()) << "No outbound peer connections will be made";
        }

        // VFALCO NOTE the state timer resets the deadlock detector.
        //
        networkOPs_->setStateTimer();
    }
    else
    {
        JLOG(journal_.warn()) << "Running in standalone mode";

        networkOPs_->setStandAlone();
    }

    if (config_->canSign())
    {
        JLOG(journal_.warn()) << "*** The server is configured to allow the "
                                 "'sign' and 'sign_for'";
        JLOG(journal_.warn()) << "*** commands. These commands have security "
                                 "implications and have";
        JLOG(journal_.warn()) << "*** been deprecated. They will be removed "
                                 "in a future release of";
        JLOG(journal_.warn()) << "*** xrpld.";
        JLOG(journal_.warn()) << "*** If you do not use them to sign "
                                 "transactions please edit your";
        JLOG(journal_.warn()) << "*** configuration file and remove the [enable_signing] stanza.";
        JLOG(journal_.warn()) << "*** If you do use them to sign transactions "
                                 "please migrate to a";
        JLOG(journal_.warn()) << "*** standalone signing solution as soon as possible.";
    }

    //
    // Execute start up rpc commands.
    //
    // One span over the batch, so each startup command's rpc.command.* span has
    // a parent. A fresh root, created only when the section has commands.
    auto const& startupCommands = config_->section(Sections::kRpcStartup).lines();
    if (!startupCommands.empty())
    {
        auto const startupSpan = telemetry::ScopedSpanGuard::freshRoot(
            telemetry::TraceCategory::Rpc,
            telemetry::rpc_span::prefix::rpc,
            telemetry::rpc_span::op::startup,
            telemetry::SpanRole::Internal);

        for (auto const& cmd : startupCommands)
        {
            json::Reader jrReader;
            json::Value jvCommand;

            if (!jrReader.parse(cmd, jvCommand))
            {
                JLOG(journal_.fatal())
                    << "Couldn't parse entry in [" << Sections::kRpcStartup << "]: '" << cmd;
            }

            if (!config_->quiet())
            {
                JLOG(journal_.fatal()) << "Startup RPC: " << jvCommand << std::endl;
            }

            resource::Charge loadType = resource::kFeeReferenceRpc;
            resource::Consumer c;
            rpc::JsonContext context{
                {
                    .j = getJournal("RPCHandler"),
                    .app = *this,
                    .loadType = loadType,
                    .netOps = getOPs(),
                    .ledgerMaster = getLedgerMaster(),
                    .consumer = c,
                    .role = Role::ADMIN,
                    .coro = {},
                    .infoSub = {},
                    .apiVersion = rpc::kApiMaximumSupportedVersion,
                },
                jvCommand,
            };

            json::Value jvResult;
            rpc::doCommand(context, jvResult);

            if (!config_->quiet())
            {
                JLOG(journal_.fatal()) << "Result: " << jvResult << std::endl;
            }
        }
    }

    validatorSites_->start();

    return true;
}

void
ApplicationImp::start(bool withTimers)
{
    JLOG(journal_.info()) << "Application starting. Version is " << build_info::getVersionString();

    if (withTimers)
    {
        setSweepTimer();
        setEntropyTimer();
    }

    io_latency_sampler_.start();
    resolver_->start();
    loadManager_->start();
    shaMapStore_->start();
    if (overlay_)
        overlay_->start();

    if (grpcServer_->start())
        fixConfigPorts(*config_, {{Sections::kPortGrpc, grpcServer_->getEndpoint()}});

    ledgerCleaner_->start();
    perfLog_->start();
}

void
ApplicationImp::startTelemetry() const
{
    telemetry_->start();
}

void
ApplicationImp::startTelemetryGauges() const
{
    metricGauges_->startAsyncGauges();
}

void
ApplicationImp::stopMetricsRegistry() const
{
    // Detach first, then stop. Detaching guarantees no gauge callback reads an
    // application service or the meter after this point; stop() then closes the
    // recording gate and destroys the provider. Reversed, a callback already
    // running on the OTel reader thread could touch a destroyed provider.
    metricGauges_->detachCallbacks();
    metricsRegistry_->stop();
}

void
ApplicationImp::run()
{
    if (!config_->standalone())
    {
        // VFALCO NOTE This seems unnecessary. If we properly refactor the load
        //             manager then the stall detector can just always be
        //             "armed"
        //
        getLoadManager().activateStallDetector();
    }

    isTimeToStop.wait(false, std::memory_order_relaxed);

    JLOG(journal_.debug()) << "Application stopping";

    io_latency_sampler_.cancelAsync();

    // VFALCO Enormous hack, we have to force the probe to cancel
    //        before we stop the io_context queue or else it never
    //        unblocks in its destructor. The fix is to make all
    //        io_objects gracefully handle exit so that we can
    //        naturally return from io_context::run() instead of
    //        forcing a call to io_context::stop()
    io_latency_sampler_.cancel();

    resolver_->stopAsync();

    // NIKB This is a hack - we need to wait for the resolver to
    //      stop. before we stop the io_server_queue or weird
    //      things will happen.
    resolver_->stop();

    {
        try
        {
            sweepTimer_.cancel();
        }
        catch (boost::system::system_error const& e)
        {
            JLOG(journal_.error()) << "Application: sweepTimer cancel error: " << e.what();
        }

        try
        {
            entropyTimer_.cancel();
        }
        catch (boost::system::system_error const& e)
        {
            JLOG(journal_.error()) << "Application: entropyTimer cancel error: " << e.what();
        }
    }

    // Make sure that any waitHandlers pending in our timers are done
    // before we declare ourselves stopped.
    using namespace std::chrono_literals;

    waitHandlerCounter_.join("Application", 1s, journal_);

    validations_.flush();

    validatorSites_->stop();

    // TODO Store manifests in manifests.sqlite instead of wallet.db
    validatorManifests_->save(getWalletDB(), "ValidatorManifests", [this](PublicKey const& pubKey) {
        return getValidators().listed(pubKey);
    });

    publisherManifests_->save(getWalletDB(), "PublisherManifests", [this](PublicKey const& pubKey) {
        return getValidators().trustedPublisher(pubKey);
    });

    // Both observers stop before any service below is stopped. The collector's
    // gauge callbacks run hook handlers that read ledgerMaster_, networkOPs_,
    // the peer finder, the job queue and overlay_; the metric gauges' callbacks
    // run on the OTel reader thread and read nodeStore_, overlay_, networkOPs_,
    // loadManager_, ledgerMaster, inboundLedgers and more. Each call returns
    // once no callback is running or can start.
    collectorManager_->collector()->onCollectionStopping();
    stopMetricsRegistry();

    // The order of these stop calls is delicate.
    // Re-ordering them risks undefined behavior.
    loadManager_->stop();

    shaMapStore_->stop();
    jobQueue_->stop();
    if (overlay_)
        overlay_->stop();
    grpcServer_->stop();
    networkOPs_->stop();
    serverHandler_->stop();
    ledgerReplayer_->stop();
    inboundTransactions_->stop();
    inboundLedgers_->stop();
    ledgerCleaner_->stop();
    nodeStore_->stop();
    perfLog_->stop();
    // Telemetry must stop last among trace-producing components: a span that
    // ends after stop() is dropped, not exported. serverHandler_, overlay_,
    // and jobQueue_ are already stopped above, so no threads should be
    // calling startSpan() at this point.
    telemetry_->stop();

    JLOG(journal_.info()) << "Done.";
}

void
ApplicationImp::signalStop(std::string const& msg)
{
    if (!isTimeToStop.test_and_set(std::memory_order_acquire))
    {
        if (msg.empty())
        {
            JLOG(journal_.warn()) << "Server stopping";
        }
        else
        {
            JLOG(journal_.warn()) << "Server stopping: " << msg;
        }

        isTimeToStop.notify_all();
    }
}

bool
ApplicationImp::checkSigs() const
{
    return checkSigs_;
}

void
ApplicationImp::checkSigs(bool check)
{
    checkSigs_ = check;
}

bool
ApplicationImp::isStopping() const
{
    return isTimeToStop.test(std::memory_order_relaxed);
}

int
ApplicationImp::fdRequired() const
{
    // Standard handles, config file, misc I/O etc:
    int needed = 128;

    // 2x the configured peer limit for peer connections:
    if (overlay_)
        needed += 2 * overlay_->limit();

    // the number of fds needed by the backend (internally
    // doubled if online delete is enabled).
    needed += std::max(5, shaMapStore_->fdRequired());

    // One fd per incoming connection a port can accept, or
    // if no limit is set, assume it'll handle 256 clients.
    for (auto const& p : serverHandler_->setup().ports)
        needed += std::max(256, p.limit);

    // The minimum number of file descriptors we need is 1024:
    return std::max(1024, needed);
}

//------------------------------------------------------------------------------

void
ApplicationImp::startGenesisLedger()
{
    std::vector<UInt256> const initialAmendments = (config_->startUp == StartUpType::Fresh)
        ? amendmentTable_->getDesired()
        : std::vector<UInt256>{};

    std::shared_ptr<Ledger> const genesis = std::make_shared<Ledger>(
        kCreateGenesis,
        Rules{config_->features},
        config_->fees.toFees(),
        initialAmendments,
        nodeFamily_);
    ledgerMaster_->storeLedger(genesis);

    auto const next = std::make_shared<Ledger>(*genesis, getTimeKeeper().closeTime());
    next->updateSkipList();
    XRPL_ASSERT(
        next->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*next),
        "xrpl::ApplicationImp::startGenesisLedger : valid ledger fees");
    // Built locally. See Ledger::setImmutable(). Failed here rather than at storeLedger() below,
    // which would name the wrong site.
    if (!next->setImmutable())
    {
        // LCOV_EXCL_START
        logicError("startGenesisLedger: genesis ledger map is invalid");
        // LCOV_EXCL_STOP
    }
    openLedger_.emplace(next, cachedSLEs_, logs_->journal("OpenLedger"));
    ledgerMaster_->storeLedger(next);
    ledgerMaster_->switchLCL(next);
}

std::shared_ptr<Ledger>
ApplicationImp::getLastFullLedger()
{
    auto const j = getJournal("Ledger");

    try
    {
        auto const [ledger, seq, hash] =
            getLatestLedger(Rules{config_->features}, config_->fees.toFees(), *this);

        if (!ledger)
            return ledger;

        XRPL_ASSERT(
            ledger->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*ledger),
            "xrpl::ApplicationImp::getLastFullLedger : valid ledger fees");
        // Loaded locally. See Ledger::setImmutable().
        if (!ledger->setImmutable())
        {
            // LCOV_EXCL_START
            JLOG(j.error()) << "Last full ledger " << seq << " has an invalid map; ignoring it";
            UNREACHABLE("xrpl::ApplicationImp::getLastFullLedger : map is invalid");
            // Must not fall through: that would mark a damaged ledger validated.
            return {};
            // LCOV_EXCL_STOP
        }

        if (getLedgerMaster().haveLedger(seq))
            ledger->setValidated();

        if (ledger->header().hash == hash)
        {
            JLOG(j.trace()) << "Loaded ledger: " << hash;
            return ledger;
        }

        if (auto const stream = j.error())
        {
            stream << "Failed on ledger";
            json::Value p;
            addJson(p, {*ledger, nullptr, static_cast<int>(LedgerFill::Options::Full)});
            stream << p;
        }

        return {};
    }
    catch (SHAMapMissingNode const& mn)
    {
        JLOG(j.warn()) << "Ledger in database: " << mn.what();
        return {};
    }
}

std::shared_ptr<Ledger>
ApplicationImp::loadLedgerFromFile(std::string const& name)
{
    try
    {
        std::ifstream ledgerFile(name, std::ios::in);

        if (!ledgerFile)
        {
            JLOG(journal_.fatal()) << "Unable to open file '" << name << "'";
            return nullptr;
        }

        json::Reader reader;
        json::Value jLedger;

        if (!reader.parse(ledgerFile, jLedger))
        {
            JLOG(journal_.fatal()) << "Unable to parse ledger JSON";
            return nullptr;
        }

        std::reference_wrapper<json::Value> ledger(jLedger);

        // accept a wrapped ledger
        if (ledger.get().isMember("result"))
            ledger = ledger.get()["result"];

        if (ledger.get().isMember("ledger"))
            ledger = ledger.get()["ledger"];

        std::uint32_t seq = 1;
        auto closeTime = getTimeKeeper().closeTime();
        using namespace std::chrono_literals;
        auto closeTimeResolution = 30s;
        bool closeTimeEstimated = false;
        std::uint64_t totalDrops = 0;

        if (ledger.get().isMember("accountState"))
        {
            if (ledger.get().isMember(jss::ledger_index))
            {
                seq = ledger.get()[jss::ledger_index].asUInt();
            }

            if (ledger.get().isMember("close_time"))
            {
                using Tp = NetClock::time_point;
                using D = Tp::duration;
                closeTime = Tp{D{ledger.get()["close_time"].asUInt()}};
            }
            if (ledger.get().isMember("close_time_resolution"))
            {
                using namespace std::chrono;
                closeTimeResolution = seconds{ledger.get()["close_time_resolution"].asUInt()};
            }
            if (ledger.get().isMember("close_time_estimated"))
            {
                closeTimeEstimated = ledger.get()["close_time_estimated"].asBool();
            }
            if (ledger.get().isMember("total_coins"))
            {
                totalDrops =
                    beast::lexicalCastThrow<std::uint64_t>(ledger.get()["total_coins"].asString());
            }

            ledger = ledger.get()["accountState"];
        }

        if (!ledger.get().isArrayOrNull())
        {
            JLOG(journal_.fatal()) << "State nodes must be an array";
            return nullptr;
        }

        auto loadLedger = std::make_shared<Ledger>(
            seq, closeTime, Rules{config_->features}, config_->fees.toFees(), nodeFamily_);
        loadLedger->setTotalDrops(totalDrops);

        for (json::UInt index = 0; index < ledger.get().size(); ++index)
        {
            json::Value& entry = ledger.get()[index];

            if (!entry.isObjectOrNull())
            {
                JLOG(journal_.fatal()) << "Invalid entry in ledger";
                return nullptr;
            }

            UInt256 uIndex;

            if (!uIndex.parseHex(entry[jss::index].asString()))
            {
                JLOG(journal_.fatal()) << "Invalid entry in ledger";
                return nullptr;
            }

            entry.removeMember(jss::index);

            STParsedJSONObject stp("sle", ledger.get()[index]);

            if (!stp.object || uIndex.isZero())
            {
                JLOG(journal_.fatal()) << "Invalid entry in ledger";
                return nullptr;
            }

            // VFALCO TODO This is the only place that
            //             constructor is used, try to remove it
            STLedgerEntry const sle(*stp.object, uIndex);

            if (!loadLedger->addSLE(sle))
            {
                JLOG(journal_.fatal()) << "Couldn't add serialized ledger: " << uIndex;
                return nullptr;
            }
        }

        loadLedger->stateMap().flushDirty(NodeObjectType::AccountNode);

        XRPL_ASSERT(
            loadLedger->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*loadLedger),
            "xrpl::ApplicationImp::loadLedgerFromFile : valid ledger fees");
        // Built locally. See Ledger::setImmutable(). The caller handles a failure return, so this
        // returns rather than treating it as unreachable.
        if (!loadLedger->setAccepted(closeTime, closeTimeResolution, !closeTimeEstimated))
        {
            // LCOV_EXCL_START
            JLOG(journal_.fatal()) << "Ledger from file has an invalid map";
            UNREACHABLE("xrpl::ApplicationImp::loadLedgerFromFile : map is invalid");
            return nullptr;
            // LCOV_EXCL_STOP
        }

        return loadLedger;
    }
    catch (std::exception const& x)
    {
        JLOG(journal_.fatal()) << "Ledger contains invalid data: " << x.what();
        return nullptr;
    }
}

bool
ApplicationImp::loadOldLedger(
    std::string const& ledgerID,
    bool replay,
    bool isFileName,
    std::optional<UInt256> trapTxID)
{
    try
    {
        std::shared_ptr<Ledger const> loadLedger, replayLedger;

        if (isFileName)
        {
            if (!ledgerID.empty())
                loadLedger = loadLedgerFromFile(ledgerID);
        }
        else if (ledgerID.length() == 64)
        {
            UInt256 hash;

            if (hash.parseHex(ledgerID))
            {
                loadLedger =
                    loadByHash(hash, Rules{config_->features}, config_->fees.toFees(), *this);

                if (!loadLedger)
                {
                    // Try to build the ledger from the back end
                    auto const il = std::make_shared<InboundLedger>(
                        *this,
                        hash,
                        0,
                        InboundLedger::Reason::GENERIC,
                        stopwatch(),
                        makeDummyPeerSet(*this));
                    if (il->checkLocal())
                        loadLedger = il->getLedger();
                }
            }
        }
        else if (ledgerID.empty() || boost::iequals(ledgerID, "latest"))
        {
            loadLedger = getLastFullLedger();
        }
        else
        {
            // assume by sequence
            std::uint32_t index = 0;

            if (beast::lexicalCastChecked(index, ledgerID))
            {
                loadLedger =
                    loadByIndex(index, Rules{config_->features}, config_->fees.toFees(), *this);
            }
        }

        if (!loadLedger)
            return false;

        if (replay)
        {
            // Replay a ledger close with same prior ledger and transactions

            // this ledger holds the transactions we want to replay
            replayLedger = loadLedger;

            JLOG(journal_.info()) << "Loading parent ledger";

            loadLedger = loadByHash(
                replayLedger->header().parentHash,
                Rules{config_->features},
                config_->fees.toFees(),
                *this);
            if (!loadLedger)
            {
                JLOG(journal_.info()) << "Loading parent ledger from node store";

                // Try to build the ledger from the back end
                auto const il = std::make_shared<InboundLedger>(
                    *this,
                    replayLedger->header().parentHash,
                    0,
                    InboundLedger::Reason::GENERIC,
                    stopwatch(),
                    makeDummyPeerSet(*this));

                if (il->checkLocal())
                    loadLedger = il->getLedger();

                if (!loadLedger)
                {
                    // LCOV_EXCL_START
                    JLOG(journal_.fatal()) << "Replay ledger missing/damaged";
                    UNREACHABLE(
                        "xrpl::ApplicationImp::loadOldLedger : replay ledger "
                        "missing/damaged");
                    return false;
                    // LCOV_EXCL_STOP
                }
            }
        }
        using namespace std::chrono_literals;
        using namespace date;
        static constexpr NetClock::time_point kLedgerWarnTimePoint{
            sys_days{January / 1 / 2018} - sys_days{January / 1 / 2000}};
        if (loadLedger->header().closeTime < kLedgerWarnTimePoint)
        {
            JLOG(journal_.fatal()) << "\n\n***  WARNING   ***\n"
                                      "You are replaying a ledger from before "
                                   << to_string(kLedgerWarnTimePoint)
                                   << " UTC.\n"
                                      "This replay will not handle your ledger as it was "
                                      "originally "
                                      "handled.\nConsider running an earlier version of xrpld "
                                      "to "
                                      "get the older rules.\n*** CONTINUING ***\n";
        }

        JLOG(journal_.info()) << "Loading ledger " << loadLedger->header().hash
                              << " seq:" << loadLedger->header().seq;

        if (loadLedger->header().accountHash.isZero())
        {
            // LCOV_EXCL_START
            JLOG(journal_.fatal()) << "Ledger is empty.";
            UNREACHABLE("xrpl::ApplicationImp::loadOldLedger : ledger is empty");
            return false;
            // LCOV_EXCL_STOP
        }

        if (!loadLedger->walkLedger(getJournal("Ledger"), true))
        {
            // LCOV_EXCL_START
            JLOG(journal_.fatal()) << "Ledger is missing nodes.";
            UNREACHABLE(
                "xrpl::ApplicationImp::loadOldLedger : ledger is missing "
                "nodes");
            return false;
            // LCOV_EXCL_STOP
        }

        if (!loadLedger->isSensible())
        {
            // LCOV_EXCL_START
            json::Value j = getJson({*loadLedger, {}});
            j[jss::accountTreeHash] = to_string(loadLedger->header().accountHash);
            j[jss::transTreeHash] = to_string(loadLedger->header().txHash);
            JLOG(journal_.fatal()) << "Ledger is not sensible: " << j;
            UNREACHABLE(
                "xrpl::ApplicationImp::loadOldLedger : ledger is not "
                "sensible");
            return false;
            // LCOV_EXCL_STOP
        }

        ledgerMaster_->setLedgerRangePresent(loadLedger->header().seq, loadLedger->header().seq);

        ledgerMaster_->switchLCL(loadLedger);
        loadLedger->setValidated();
        ledgerMaster_->setFullLedger(loadLedger, true, false);
        openLedger_.emplace(loadLedger, cachedSLEs_, logs_->journal("OpenLedger"));

        if (replay)
        {
            // inject transaction(s) from the replayLedger into our open ledger
            // and build replay structure
            auto replayData = std::make_unique<LedgerReplay>(loadLedger, replayLedger);

            for (auto const& [_, tx] : replayData->orderedTxns())
            {
                (void)_;
                auto txID = tx->getTransactionID();
                if (trapTxID == txID)
                {
                    trapTxID_ = txID;
                    JLOG(journal_.debug()) << "Trap transaction set: " << txID;
                }

                auto s = std::make_shared<Serializer>();
                tx->add(*s);

                forceValidity(getHashRouter(), txID, Validity::SigGoodOnly);

                // emplaced during initialization before any caller
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                openLedger_->modify([&txID, &s](OpenView& view, beast::Journal j) {
                    view.rawTxInsert(txID, std::move(s), nullptr);
                    return true;
                });
            }

            ledgerMaster_->takeReplay(std::move(replayData));

            if (trapTxID && !trapTxID_)
            {
                JLOG(journal_.fatal()) << "Ledger " << replayLedger->header().seq
                                       << " does not contain the transaction hash " << *trapTxID;
                return false;
            }
        }
    }
    catch (SHAMapMissingNode const& mn)
    {
        JLOG(journal_.fatal()) << "While loading specified ledger: " << mn.what();
        return false;
    }
    catch (boost::bad_lexical_cast&)
    {
        JLOG(journal_.fatal()) << "Ledger specified '" << ledgerID << "' is not valid";
        return false;
    }

    return true;
}

bool
ApplicationImp::serverOkay(std::string& reason)
{
    if (!config().elbSupport)
        return true;

    if (isStopping())
    {
        reason = "Server is shutting down";
        return false;
    }

    if (getOPs().isNeedNetworkLedger())
    {
        reason = "Not synchronized with network yet";
        return false;
    }

    if (getOPs().isAmendmentBlocked())
    {
        reason = "Server version too old";
        return false;
    }

    if (getOPs().isUNLBlocked())
    {
        reason = "No valid validator list available";
        return false;
    }

    if (getOPs().getOperatingMode() < OperatingMode::SYNCING)
    {
        reason = "Not synchronized with network";
        return false;
    }

    if (!getLedgerMaster().isCaughtUp(reason))
        return false;

    if (getFeeTrack().isLoadedLocal())
    {
        reason = "Too much load";
        return false;
    }

    return true;
}

beast::Journal
ApplicationImp::getJournal(std::string const& name)
{
    return logs_->journal(name);
}

void
ApplicationImp::setMaxDisallowedLedger()
{
    auto seq = getRelationalDatabase().getMaxLedgerSeq();
    if (seq)
        maxDisallowedLedger_ = *seq;

    JLOG(journal_.trace()) << "Max persisted ledger is " << maxDisallowedLedger_;
}

//------------------------------------------------------------------------------

Application::Application() : beast::PropertyStream::Source("app")
{
}

//------------------------------------------------------------------------------

std::unique_ptr<Application>
makeApplication(
    std::unique_ptr<Config> config,
    std::unique_ptr<Logs> logs,
    std::unique_ptr<TimeKeeper> timeKeeper)
{
    // No identity supplied, so mint one. setup() stores it if the wallet holds
    // none, which is what a standalone run and a test Application do anyway.
    return makeApplication(
        std::move(config),
        std::move(logs),
        std::move(timeKeeper),
        randomKeyPair(KeyType::Secp256k1));
}

std::unique_ptr<Application>
makeApplication(
    std::unique_ptr<Config> config,
    std::unique_ptr<Logs> logs,
    std::unique_ptr<TimeKeeper> timeKeeper,
    std::pair<PublicKey, SecretKey> const& nodeIdentity)
{
    return std::make_unique<ApplicationImp>(
        std::move(config), std::move(logs), std::move(timeKeeper), nodeIdentity);
}

void
fixConfigPorts(Config& config, Endpoints const& endpoints)
{
    for (auto const& [name, ep] : endpoints)
    {
        if (!config.exists(name))
            continue;

        auto& section = config[name];
        auto const optPort = section.get(Keys::kPort);
        if (optPort)
        {
            auto const port = beast::lexicalCast<std::uint16_t>(*optPort);
            if (port == 0u)
                section.set(Keys::kPort, std::to_string(ep.port()));
        }
    }
}

}  // namespace xrpl
