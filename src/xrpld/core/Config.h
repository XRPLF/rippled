#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/core/StartUpType.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/SystemParameters.h>  // VFALCO Breaks levelization
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/rdb/DatabaseCon.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl {

class Rules;

//------------------------------------------------------------------------------

enum class SizedItem : std::size_t {
    SweepInterval = 0,
    TreeCacheSize,
    TreeCacheAge,
    LedgerSize,
    LedgerAge,
    LedgerFetch,
    HashNodeDbCache,
    TxnDbCache,
    LgrDbCache,
    OpenFinalLimit,
    BurstSize,
    RamSizeGb,
    AccountIdCacheSize,
};

/**
 * Fee schedule for startup / standalone, and to vote for.
 * During voting ledgers, the FeeVote logic will try to move towards
 * these values when injecting fee-setting transactions.
 * A default-constructed Setup contains recommended values.
 */
struct FeeSetup
{
    /**
     * The cost of a reference transaction in drops.
     */
    XRPAmount referenceFee{10};

    /**
     * The account reserve requirement in drops.
     */
    XRPAmount accountReserve{1 * kDropsPerXrp};

    /**
     * The per-owned item reserve requirement in drops.
     * @remarks 200,000 drops is 0.2 XRP.
     */
    XRPAmount ownerReserve{200'000};

    /**
     * The gas limit for Feature Extensions.
     */
    std::uint32_t gasLimit{kDefaultGasLimit};

    /**
     * The bytecode size limit for Feature Extensions.
     */
    std::uint32_t bytecodeSizeLimit{kDefaultBytecodeSizeLimit};

    /**
     * The price of 1 WASM gas, in micro-drops.
     */
    std::uint32_t gasPrice{kDefaultGasPrice};

    /* (Remember to update the example cfg files when changing any of these
     * values.) */

    /**
     * Convert to a Fees object for use with Ledger construction.
     */
    [[nodiscard]] Fees
    toFees() const
    {
        return Fees{
            referenceFee, accountReserve, ownerReserve, gasLimit, bytecodeSizeLimit, gasPrice};
    }
};

static_assert(
    FeeSetup{}.referenceFee == XRPAmount{10},
    "Default FeeSetup.referenceFee has been modified, please verify if change is correct.");
static_assert(
    FeeSetup{}.accountReserve == XRPAmount{1 * kDropsPerXrp},
    "Default FeeSetup.accountReserve has been modified, please verify if change is correct.");
static_assert(
    FeeSetup{}.ownerReserve == XRPAmount{200'000},
    "Default FeeSetup.ownerReserve has been modified, please verify if change is correct.");

//  This entire derived class is deprecated.
//  For new config information use the style implied
//  in the base class. For existing config information
//  try to refactor code to use the new style.
//
class Config : public BasicConfig
{
public:
    // Settings related to the configuration file location and directories
    static constexpr std::string_view kConfigFileName = "xrpld.cfg";
    static constexpr std::string_view kConfigLegacyName = "rippled.cfg";
    static constexpr std::string_view kDatabaseDirName = "db";
    static constexpr std::string_view kValidatorsFileName = "validators.txt";

    /**
     * Returns the full path and filename of the debug log file.
     */
    [[nodiscard]] std::filesystem::path
    getDebugLogFile() const;

public:
    std::filesystem::path configDir;

private:
    std::filesystem::path debugLogfile_;

    /**
     * Read and parse the given config file.
     *
     * @param configFile Path of the config file to read.
     * @throws std::runtime_error When the file cannot be read, or its contents
     *         are invalid.
     */
    void
    load(std::filesystem::path const& configFile);
    beast::Journal const j_;

    bool quiet_ = false;   // Minimize logging verbosity.
    bool silent_ = false;  // No output to console after startup.
    /**
     * Operate in stand-alone mode.
     *
     * In stand alone mode:
     *
     * - Peer connections are not attempted or accepted
     * - The ledger is not advanced automatically.
     * - If no ledger is loaded, the default ledger with the root
     *   account is created.
     */
    bool runStandalone_ = false;

    bool useTxTables_ = true;

    /**
     * Determines if the server will sign a tx, given an account's secret seed.
     *
     * In the past, this was allowed, but this functionality can have security
     * implications. The new default is to not allow this functionality, but
     * a config option is included to enable this.
     */
    bool signingEnabled_ = false;

    /**
     * The methods from [disabled_public_rpcs], which the server will not run for
     * non-admin users.
     */
    std::set<std::string, std::less<>> disabledPublicRpcs_;

    // The amount of RAM, in bytes, that we detected on this system.
    std::uint64_t const ramSize_;

public:
    bool doImport = false;
    bool elbSupport = false;

    /**
     * Whether the LoadManager raises and lowers the local load fee once a
     * second. Set by the [local_load_fee_updates] stanza, which takes 0, 1,
     * true or false in any letter case. True when the stanza is absent. When
     * false, the local fee stays normal. Then LoadFeeTrack::isLoadedLocal()
     * stays false too.
     */
    bool localLoadFeeUpdatesEnabled = true;

    // Entries from [ips] config stanza
    std::vector<std::string> ips;

    // Entries from [ips_fixed] config stanza
    std::vector<std::string> ipsFixed;

    StartUpType startUp = StartUpType::Normal;

    bool startValid = false;

    std::string startLedger;

    std::optional<UInt256> trapTxHash;

    // Network parameters
    uint32_t networkId = 0;

    // Note: The following parameters do not relate to the UNL or trust at all
    // Minimum number of nodes to consider the network present
    std::size_t networkQuorum = 1;

    // Peer networking parameters

    /**
     * How to handle a validation from an untrusted validator, set by
     * `[relay_validations]`. 1 ("all") processes it. It relays it when
     * `Validations::add` stores it as current. It also relays it when `add`
     * finds it `Conflicting` or `Multiple` and its signer is listed, and when
     * its signer is not listed, so it is not stored.
     * 0 ("trusted") processes it without relaying it. -1 ("drop_untrusted")
     * drops it unprocessed.
     *
     * Under 1 and 0, `PeerImp::checkValidation` also relays one from a cluster
     * peer, whatever its outcome. Being a cluster peer exempts it from none of
     * the earlier checks. In particular, it is still dropped if the sending
     * peer is tracked as `Diverged` or this node is locally loaded
     * (`PeerImp::queueValidation`), or if its signature fails
     * (`PeerImp::checkValidation`).
     */
    int relayUntrustedValidations = 1;

    /**
     * How to handle a proposal from an untrusted validator, set by
     * `[relay_proposals]`. 1 ("all") relays it, 0 ("trusted") does not, and
     * -1 ("drop_untrusted") drops it unprocessed.
     *
     * Under 1 and 0, `PeerImp::checkPropose` also relays one from a cluster
     * peer. Unlike a validation, a proposal from a cluster peer skips the
     * local-load check (`PeerImp::onMessage`) and the signature check
     * (`PeerImp::checkPropose`). It is still dropped if the sending peer is
     * tracked as `Diverged`.
     */
    int relayUntrustedProposals = 0;

    // True to ask peers not to relay current IP.
    bool peerPrivate = false;
    // peers_max is a legacy configuration, which is going to be replaced
    // with individual inbound peers peers_in_max and outbound peers
    // peers_out_max configuration. for now we support both the legacy and
    // the new configuration. if peers_max is configured then peers_in_max and
    // peers_out_max are ignored.
    std::size_t peersMax = 0;
    std::size_t peersOutMax = 0;
    std::size_t peersInMax = 0;

    // Path searching: these were reasonable default values at some point but
    //                 further research is needed to decide if they still are
    //                 and whether all of them are needed.
    //
    //                 The performance and resource consumption of a server can
    //                 be dramatically impacted by changing these configuration
    //                 options; higher values result in exponentially higher
    //                 resource usage.
    //
    //                 Servers operating as validators disable path finding by
    //                 default by setting the `PATH_SEARCH_MAX` option to 0
    //                 unless it is explicitly set in the configuration file.
    int pathSearchOld = 2;
    int pathSearch = 2;
    int pathSearchFast = 2;
    int pathSearchMax = 3;

    // Validation
    std::optional<std::size_t> validationQuorum;  // validations to consider ledger authoritative

    FeeSetup fees;

    // Node storage configuration
    std::uint32_t ledgerHistory = 256;
    std::uint32_t fetchDepth = 1000000000;

    // Tunable that adjusts various parameters, typically associated
    // with hardware parameters (RAM size and CPU cores). The default
    // is 'tiny'.
    std::size_t nodeSize = 0;

    bool sslVerify = true;
    std::string sslVerifyFile;
    std::string sslVerifyDir;

    // Compression
    bool compression = false;

    // Enable the experimental Ledger Replay functionality
    bool ledgerReplay = false;

    // [ledger_build] max_cached_items: the most keys the cache of
    // BuildReadView holds while a ledger is built. BuildReadView parses each
    // ledger entry once per build instead of on every read. Unset means use
    // the built-in default (kDefaultMaxEntries in BuildReadView.h); 0 turns
    // the cache off.
    std::optional<std::size_t> ledgerBuildEntryCacheMaxEntries;
    static constexpr std::size_t kMaxLedgerBuildEntryCacheMaxEntries = 10'000'000;

    // Work queue limits
    int maxTransactions = 250;
    static constexpr int kMaxJobQueueTx = 1000;
    static constexpr int kMinJobQueueTx = 100;

    // Optional override for the per-connection subscription cap. Unset means
    // use the built-in default (kMaxSubscriptionsPerConnection in InfoSub.h).
    // Kept as an override here, rather than the default itself, so the core
    // module need not depend on the server module that owns the constant.
    std::optional<std::size_t> maxSubscriptionsPerConnection;

    // Amendment majority time
    std::chrono::seconds amendmentMajorityTime = kDefaultAmendmentMajorityTime;

    // Thread pool configuration (0 = choose for me)
    int workers = 0;          // jobqueue thread count. default: upto 6
    int ioWorkers = 0;        // io svc thread count. default: 2
    int prefetchWorkers = 0;  // prefetch thread count. default: 4

    // Can only be set in code, specifically unit tests
    bool forceMultiThread = false;

    // Normally the sweep timer is automatically deduced based on the node
    // size, but we allow admins to explicitly set it in the config.
    std::optional<int> sweepInterval;

    // Reduce-relay - Experimental parameters to control p2p routing algorithms

    // Enable base squelching of duplicate validation/proposal messages
    bool vpReduceRelayBaseSquelchEnable = false;

    /**
     * //////////////////  !!TEMPORARY CODE BLOCK!! ////////////////////////
     */
    // Temporary squelching config for the peers selected as a source of  //
    // validator messages. The config must be removed once squelching is  //
    // made the default routing algorithm                                 //
    std::size_t vpReduceRelaySquelchMaxSelectedPeers = 5;
    /**
     * //////////////    END OF TEMPORARY CODE BLOCK    /////////////////////
     */

    // Transaction reduce-relay feature
    bool txReduceRelayEnable = false;
    // If tx reduce-relay feature is disabled
    // and this flag is enabled then some
    // tx-related metrics is collected. It
    // is ignored if tx reduce-relay feature is
    // enabled. It is used in debugging to compare
    // metrics with the feature disabled/enabled.
    bool txReduceRelayMetrics = false;
    // Minimum peers a server should have before
    // selecting random peers
    std::size_t txReduceRelayMinPeers = 20;
    // Percentage of peers with the tx reduce-relay feature enabled
    // to relay to out of total active peers
    std::size_t txRelayPercentage = 25;

    // These override the command line client settings
    std::optional<beast::ip::Endpoint> rpcIp;

    std::unordered_set<UInt256, beast::Uhash<>> features;

    std::string serverDomain;

    // How long can a peer remain in the "unknown" state
    std::chrono::seconds maxUnknownTime{600};

    // How long can a peer remain in the "diverged" state
    std::chrono::seconds maxDivergedTime{300};

    // Optional overrides for how many manifests are kept in the cache and
    // carried in one TMManifests message, split by whether this node lists the
    // validator. Unset means use the built-in defaults (kMaxUntrustedCount and
    // kMaxTrustedCount in Manifest.h). Kept as overrides here, rather than the
    // defaults themselves, so the core module need not depend on the server
    // module that owns the constants.
    std::optional<std::size_t> maxUntrustedCount;
    std::optional<std::size_t> maxTrustedCount;

    // Bounds for both counts above. The lower bound leaves room for a small
    // network or a deliberately tight limit; note that setting a count below
    // what peers actually send means their manifest messages are dropped for
    // being oversized. The upper bound keeps the implied message size well
    // under the overall protocol message limit. Peers charge a TMManifests
    // larger than the upper bound allows as oversized (MessageLimits).
    static constexpr std::size_t kMinManifestCount = 50;
    static constexpr std::size_t kMaxManifestCount = 1000;

    // Enable the beta API version
    bool betaRpcApi = false;

    // First, attempt to load the latest ledger directly from disk.
    bool fastLoad = false;
    // When starting xrpld with existing database it do not know it has those
    // ledgers locally until the server naturally tries to backfill. This makes
    // is difficult to test some functionality (in particular performance
    // testing sidechains). With this variable the user is able to force xrpld
    // to consider the ledger range to be present. It should be used for testing
    // only.
    std::optional<std::pair<std::uint32_t, std::uint32_t>> forcedLedgerRangePresent;

    std::optional<std::size_t> validatorListThreshold;

public:
    Config();

    /**
     * Set up the configuration and determine the config and data directories.
     *
     * When no config file is named, searches the working directory, then the XDG
     * config directory when HOME is set, then the system config directory, and
     * takes the first holding a config file under either name.
     *
     * Be very careful to make sure these bool params are in the right order.
     *
     * @param strConf Path of the config file, or empty to search for it.
     * @param bQuiet Whether to minimize logging verbosity.
     * @param bSilent Whether to write no console output after startup.
     * @param bStandalone Whether to operate in stand-alone mode.
     * @return True when a config file was found and read. False means the
     *         search found none, and writes the directories it tried to
     *         stderr. The defaults and the SSL context are still set up; only
     *         the data directory is skipped.
     * @throws std::runtime_error When a config file was found but cannot be
     *         read, when its contents are invalid, or when the data directory
     *         cannot be created.
     */
    [[nodiscard]] bool
    setup(std::string const& strConf, bool bQuiet, bool bSilent, bool bStandalone);

    void
    setupControl(bool bQuiet, bool bSilent, bool bStandalone);

    /**
     * Load the config from the contents of the string.
     *
     * @param fileContents String representing the config contents.
     */
    void
    loadFromString(std::string const& fileContents);

    [[nodiscard]] bool
    quiet() const
    {
        return quiet_;
    }
    [[nodiscard]] bool
    silent() const
    {
        return silent_;
    }
    [[nodiscard]] bool
    standalone() const
    {
        return runStandalone_;
    }

    [[nodiscard]] bool
    useTxTables() const
    {
        return useTxTables_;
    }

    [[nodiscard]] bool
    canSign() const
    {
        return signingEnabled_;
    }

    [[nodiscard]] std::set<std::string, std::less<>> const&
    disabledPublicRpcs() const
    {
        return disabledPublicRpcs_;
    }

    /**
     * Retrieve the default value for the item at the specified node size
     *
     * @param item The item for which the default value is needed
     * @param node Optional value, used to adjust the result to match the
     *             size of a node (0: tiny, ..., 4: huge). If unseated,
     *             uses the configured size (NODE_SIZE).
     *
     * @throws This method can throw std::out_of_range if you ask for values
     *         that it does not recognize or request a non-default node-size.
     *
     * @return The value for the requested item.
     *
     * @note The defaults are selected so as to be reasonable, but the node
     *       size is an imprecise metric that combines multiple aspects of
     *       the underlying system; this means that we can't provide optimal
     *       defaults in the code for every case.
     */
    [[nodiscard]] int
    getValueFor(SizedItem item, std::optional<std::size_t> node = std::nullopt) const;

    [[nodiscard]] beast::Journal
    journal() const
    {
        return j_;
    }
};

FeeSetup
setupFeeVote(Section const& section);

DatabaseCon::Setup
setupDatabaseCon(Config const& c, std::optional<beast::Journal> j = std::nullopt);

}  // namespace xrpl
