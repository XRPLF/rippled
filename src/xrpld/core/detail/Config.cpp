// cspell:words totalram
#include <xrpld/core/Config.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/core/LexicalCast.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/net/HTTPClient.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/rdb/DBInit.h>
#include <xrpl/rdb/DatabaseCon.h>

#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/multiprecision/detail/endian.hpp>
#include <boost/predef.h>
#include <boost/regex.hpp>  // IWYU pragma: keep
#include <boost/regex/v5/regex.hpp>
#include <boost/regex/v5/regex_match.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if BOOST_OS_WINDOWS
#include <sysinfoapi.h>

namespace xrpl::detail {

[[nodiscard]] std::uint64_t
getMemorySize()
{
    if (MEMORYSTATUSEX msx{sizeof(MEMORYSTATUSEX)}; GlobalMemoryStatusEx(&msx))
        return static_cast<std::uint64_t>(msx.ullTotalPhys);

    return 0;
}

}  // namespace xrpl::detail

#endif

#if BOOST_OS_LINUX
#include <sys/sysinfo.h>  // IWYU pragma: keep

namespace xrpl::detail {

[[nodiscard]] std::uint64_t
getMemorySize()
{
    if (struct sysinfo si{}; sysinfo(&si) == 0)
        return static_cast<std::uint64_t>(si.totalram) * si.mem_unit;

    return 0;
}

}  // namespace xrpl::detail

#endif

#if BOOST_OS_MACOS
#include <sys/sysctl.h>

namespace xrpl::detail {

[[nodiscard]] std::uint64_t
getMemorySize()
{
    int mib[] = {CTL_HW, HW_MEMSIZE};
    std::int64_t ram = 0;
    size_t size = sizeof(ram);

    if (sysctl(mib, 2, &ram, &size, nullptr, 0) == 0)
        return static_cast<std::uint64_t>(ram);

    return 0;
}

}  // namespace xrpl::detail

#endif

namespace xrpl {

// clang-format off
// The configurable node sizes are "tiny", "small", "medium", "large", "huge"
inline constexpr std::array<std::pair<SizedItem, std::array<int, kMaxNodeSize + 1>>, 13>
kSizedItems
{{
    // FIXME: We should document each of these items, explaining exactly
    //        what they control and whether there exists an explicit
    //        config option that can be used to override the default.

    //                                   tiny    small   medium    large     huge
    {SizedItem::SweepInterval,      {{     10,      30,      60,      90,     120 }}},
    {SizedItem::TreeCacheSize,      {{ 262144,  524288, 2097152, 4194304, 8388608 }}},
    {SizedItem::TreeCacheAge,       {{     30,      60,      90,     120,     900 }}},
    {SizedItem::LedgerSize,         {{     32,      32,      64,     256,     384 }}},
    {SizedItem::LedgerAge,          {{     30,      60,     180,     300,     600 }}},
    {SizedItem::LedgerFetch,        {{      2,       3,       4,       5,       8 }}},
    {SizedItem::HashNodeDbCache,    {{      4,      12,      24,      64,     128 }}},
    {SizedItem::TxnDbCache,         {{      4,      12,      24,      64,     128 }}},
    {SizedItem::LgrDbCache,         {{      4,       8,      16,      32,     128 }}},
    {SizedItem::OpenFinalLimit,     {{      8,      16,      32,      64,     128 }}},
    {SizedItem::BurstSize,          {{      4,       8,      16,      32,      48 }}},
    {SizedItem::RamSizeGb,          {{      6,       8,      12,      24,       0 }}},
    {SizedItem::AccountIdCacheSize, {{  20047,   50053,   77081,  150061,  300007 }}},
},};
// clang-format on

// Ensure that the order of entries in the table corresponds to the
// order of entries in the enum:
static_assert(
    [] constexpr -> bool {
        std::underlying_type_t<SizedItem> idx = 0;

        for (auto const& i : kSizedItems)
        {
            if (static_cast<std::underlying_type_t<SizedItem>>(i.first) != idx)
                return false;

            ++idx;
        }

        return true;
    }(),
    "Mismatch between sized item enum & array indices");

// TODO: Check permissions on config file before using it.

#define SECTION_DEFAULT_NAME ""

IniFileSections
parseIniFile(std::string const& strInput, bool const bTrim)
{
    std::string strData(strInput);
    std::vector<std::string> vLines;
    IniFileSections secResult;

    // Convert DOS format to unix.
    boost::algorithm::replace_all(strData, "\r\n", "\n");

    // Convert MacOS format to unix.
    boost::algorithm::replace_all(strData, "\r", "\n");

    boost::algorithm::split(vLines, strData, boost::algorithm::is_any_of("\n"));

    // Set the default Section name.
    std::string strSection = SECTION_DEFAULT_NAME;  // NOLINT(readability-redundant-string-init)

    // Initialize the default Section.
    secResult[strSection] = IniFileSections::mapped_type();

    // Parse each line.
    for (auto& strValue : vLines)
    {
        if (bTrim)
            strValue = trimWhitespace(strValue);

        if (strValue.empty() || strValue[0] == '#')
        {
            // Blank line or comment, do nothing.
        }
        else if (strValue[0] == '[' && strValue[strValue.length() - 1] == ']')
        {
            // New Section.
            strSection = strValue.substr(1, strValue.length() - 2);
            secResult.emplace(strSection, IniFileSections::mapped_type{});
        }
        else
        {
            // Another line for Section.
            if (!strValue.empty())
                secResult[strSection].push_back(strValue);
        }
    }

    return secResult;
}

IniFileSections::mapped_type*
getIniFileSection(IniFileSections& secSource, std::string const& strSection)
{
    if (auto const it = secSource.find(strSection); it != secSource.end())
        return &it->second;

    return nullptr;
}

bool
getSingleSection(
    IniFileSections& secSource,
    std::string const& strSection,
    std::string& strValue,
    beast::Journal j)
{
    auto const pmtEntries = getIniFileSection(secSource, strSection);

    if ((pmtEntries != nullptr) && pmtEntries->size() == 1)
    {
        strValue = (*pmtEntries)[0];
        return true;
    }

    // A repeated section hides the value the operator intended. An empty
    // section (for example, a header above a commented-out value) keeps the
    // default.
    if ((pmtEntries != nullptr) && pmtEntries->size() > 1)
    {
        Throw<std::runtime_error>(
            std::format("[{}] requires exactly one value, not {}", strSection, pmtEntries->size()));
    }

    if (pmtEntries != nullptr)
    {
        JLOG(j.warn()) << "Section '" << strSection << "': requires 1 line not "
                       << pmtEntries->size() << " lines.";
    }

    return false;
}

namespace {

/**
 * Report a config value that its section does not accept.
 *
 * @param strSection The section the value came from.
 * @param strValue The rejected text.
 * @throws std::runtime_error always, naming the value and the section.
 */
[[noreturn]] void
throwInvalidSectionValue(std::string const& strSection, std::string const& strValue)
{
    Throw<std::runtime_error>(
        std::format("Invalid value '{}' in [{}] section", strValue, strSection));
}

/**
 * Parse a config value, naming its section if the text does not parse.
 *
 * @param strSection The section the value came from, for the error message.
 * @param strValue The text to parse.
 * @return The parsed value.
 * @throws std::runtime_error if strValue does not parse as T.
 */
template <class T>
T
parseSectionValue(std::string const& strSection, std::string const& strValue)
{
    if (T out{}; beast::lexicalCastChecked(out, strValue))
        return out;

    throwInvalidSectionValue(strSection, strValue);
}

/**
 * Read a single-value section and parse its value.
 *
 * @tparam T The type to parse the value as.
 * @param secSource The parsed config file.
 * @param strSection The section to read.
 * @param j Journal for the warning when the section is present but empty.
 * @return The parsed value, or std::nullopt if the section does not hold
 *         exactly one line.
 * @throws std::runtime_error if its line does not parse as T. Propagates the
 *         error that getSingleSection throws for a repeated section.
 */
template <class T>
std::optional<T>
parseSingleSection(IniFileSections& secSource, std::string const& strSection, beast::Journal j)
{
    std::string strValue;
    if (!getSingleSection(secSource, strSection, strValue, j))
        return std::nullopt;

    return parseSectionValue<T>(strSection, strValue);
}

}  // namespace

//------------------------------------------------------------------------------
//
// Config
//
//------------------------------------------------------------------------------

[[nodiscard]] static std::string
getEnvVar(char const* name)
{
    std::string value;

    if (auto const v = std::getenv(name); v != nullptr)
        value = v;

    return value;
}

namespace {

/**
 * A config directory, paired with its data directory.
 */
struct Candidate
{
    std::filesystem::path configDir;
    std::filesystem::path dataDir;
};

/**
 * List the directories to search for a config file, in order.
 *
 * These are the current working directory, then the XDG directories when the
 * home directory is set, then the system directory.
 *
 * @return The candidates, in search order.
 */
[[nodiscard]] std::vector<Candidate>
configCandidates()
{
    std::vector<Candidate> candidates;

    // The current working directory, with the databases in a subdirectory.
    auto const cwd = std::filesystem::current_path();
    candidates.emplace_back(cwd, cwd / Config::kDatabaseDirName);

    // The XDG config and data directories, which only apply when the home
    // directory is set. See
    // http://standards.freedesktop.org/basedir-spec/basedir-spec-latest.html.
    if (std::filesystem::path const home = getEnvVar("HOME"); !home.empty())
    {
        std::filesystem::path xdgConfigHome = getEnvVar("XDG_CONFIG_HOME");
        if (xdgConfigHome.empty())
        {
            // $XDG_CONFIG_HOME was not set, use default based on $HOME.
            xdgConfigHome = home / ".config";
        }
        std::filesystem::path xdgDataHome = getEnvVar("XDG_DATA_HOME");
        if (xdgDataHome.empty())
        {
            // $XDG_DATA_HOME was not set, use default based on $HOME.
            xdgDataHome = home / ".local" / "share";
        }
        candidates.emplace_back(xdgConfigHome / systemName(), xdgDataHome / systemName());
    }

    // The system config directory, as a last resort.
    candidates.emplace_back(
        std::filesystem::path("/etc") / systemName(),
        std::filesystem::path("/var/lib") / systemName());

    return candidates;
}

}  // namespace

Config::Config()
    : j_(beast::Journal::getNullSink()), ramSize_(detail::getMemorySize() / (1024 * 1024 * 1024))
{
}

void
Config::setupControl(bool bQuiet, bool bSilent, bool bStandalone)
{
    XRPL_ASSERT(nodeSize == 0, "xrpl::Config::setupControl : node size not set");

    quiet_ = bQuiet || bSilent;
    silent_ = bSilent;
    runStandalone_ = bStandalone;

    // We try to autodetect the appropriate node size by checking available
    // RAM and CPU resources. We default to "tiny" for standalone mode.
    if (!bStandalone)
    {
        // First, check against 'minimum' RAM requirements per node size:
        auto const& threshold =
            kSizedItems[std::underlying_type_t<SizedItem>(SizedItem::RamSizeGb)];

        auto ns = std::ranges::find_if(threshold.second, [this](std::size_t limit) {
            return (limit == 0) || (ramSize_ < limit);
        });

        XRPL_ASSERT(ns != threshold.second.end(), "xrpl::Config::setupControl : valid node size");

        if (ns != threshold.second.end())
            nodeSize = std::distance(threshold.second.begin(), ns);

        // Adjust the size based on the number of hardware threads of
        // execution available to us:
        if (auto const hc = std::thread::hardware_concurrency(); hc != 0)
            nodeSize = std::min<std::size_t>(hc / 2, nodeSize);
    }

    XRPL_ASSERT(nodeSize <= kMaxNodeSize, "xrpl::Config::setupControl : node size is set");
}

void
Config::setup(std::string const& strConf, bool bQuiet, bool bSilent, bool bStandalone)
{
    setupControl(bQuiet, bSilent, bStandalone);

    // Determine the config and data directories.
    // If the config file is found in the current working
    // directory, use the current working directory as the
    // config directory and that with "db" as the data
    // directory.
    std::filesystem::path dataDir;

    if (!strConf.empty())
    {
        // --conf=<path> : everything is relative that file.
        configFile_ = strConf;
        configDir = std::filesystem::absolute(configFile_);
        configDir.remove_filename();
        dataDir = configDir / kDatabaseDirName;
    }
    else
    {
        auto const candidates = configCandidates();

        // Take the first candidate holding a config file under either name.
        // When none does, the last candidate's values stand.
        for (auto const& candidate : candidates)
        {
            configDir = candidate.configDir;
            dataDir = candidate.dataDir;

            bool found = false;
            for (std::string_view const fileName : {kConfigFileName, kConfigLegacyName})
            {
                configFile_ = configDir / fileName;
                if (std::filesystem::exists(configFile_))
                {
                    found = true;
                    break;
                }
            }

            if (found)
                break;
        }
    }

    // Update default values
    load();
    {
        // load() may have set a new value for the dataDir
        std::string const dbPath(legacy(Sections::kDatabasePath));
        if (!dbPath.empty())
        {
            dataDir = std::filesystem::path(dbPath);
        }
        else if (runStandalone_)
        {
            dataDir.clear();
        }
    }

    if (!dataDir.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(dataDir, ec);

        if (ec)
            Throw<std::runtime_error>(std::format("Can not create {}", dataDir.string()));

        legacy(Sections::kDatabasePath, std::filesystem::absolute(dataDir).string());
    }

    HTTPClient::initializeSSLContext(this->sslVerifyDir, this->sslVerifyFile, this->sslVerify, j_);

    if (runStandalone_)
        ledgerHistory = 0;

    Section const ledgerTxTablesSection = section(Sections::kLedgerTxTables);
    getIfExists(ledgerTxTablesSection, Keys::kUseTxTables, useTxTables_);

    Section const& nodeDbSection{section(Sections::kNodeDatabase)};
    getIfExists(nodeDbSection, Keys::kFastLoad, fastLoad);
}

// 0 ports are allowed for unit tests, but still not allowed to be present in
// config file
static void
checkZeroPorts(Config const& config)
{
    if (!config.exists(Sections::kServer))
        return;

    for (auto const& name : config.section(Sections::kServer).values())
    {
        if (!config.exists(name))
            return;

        auto const& section = config[name];
        auto const optResult = section.get(Keys::kPort);
        if (optResult)
        {
            auto const port = beast::lexicalCast<std::uint16_t>(*optResult);
            if (port == 0u)
            {
                std::stringstream ss;
                ss << "Invalid value '" << *optResult << "' for key 'port' in [" << name << "]";
                Throw<std::runtime_error>(ss.str());
            }
        }
    }
}

void
Config::load()
{
    // NOTE: this writes to cerr because we want cout to be reserved
    // for the writing of the json response (so that stdout can be part of a
    // pipeline, for instance)
    if (!quiet_)
        std::cerr << "Loading: " << configFile_ << "\n";

    std::error_code ec;
    auto const fileContents = getFileContents(ec, configFile_);

    if (ec)
    {
        std::cerr << "Failed to read '" << configFile_ << "'." << ec.value() << ": " << ec.message()
                  << std::endl;
        return;
    }

    loadFromString(fileContents);
    checkZeroPorts(*this);
}

void
Config::loadFromString(std::string const& fileContents)
{
    IniFileSections secConfig = parseIniFile(fileContents, true);

    build(secConfig);

    if (auto s = getIniFileSection(secConfig, Sections::kIps))
        ips = *s;

    if (auto s = getIniFileSection(secConfig, Sections::kIpsFixed))
        ipsFixed = *s;

    // if the user has specified ip:port then replace : with a space.
    {
        auto const replaceColons = [](std::vector<std::string>& strVec) {
            static std::regex const kE(":([0-9]+)$");
            for (auto& line : strVec)
            {
                // skip anything that might be an ipv6 address
                if (std::count(line.begin(), line.end(), ':') != 1)
                    continue;

                std::string const result = std::regex_replace(line, kE, " $1");
                // sanity check the result of the replace, should be same length
                // as input
                if (result.size() == line.size())
                    line = result;
            }
        };

        replaceColons(ipsFixed);
        replaceColons(ips);
    }

    {
        std::string dbPath;
        if (getSingleSection(secConfig, Sections::kDatabasePath, dbPath, j_))
        {
            std::filesystem::path const p(dbPath);
            legacy(Sections::kDatabasePath, std::filesystem::absolute(p).string());
        }
    }

    std::string strTemp;

    if (getSingleSection(secConfig, Sections::kNetworkId, strTemp, j_))
    {
        if (strTemp == "main")
        {
            networkId = 0;
        }
        else if (strTemp == "testnet")
        {
            networkId = 1;
        }
        else if (strTemp == "devnet")
        {
            networkId = 2;
        }
        else
        {
            networkId = parseSectionValue<uint32_t>(Sections::kNetworkId, strTemp);
        }
    }

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kPeerPrivate, j_))
        peerPrivate = *value;

    if (auto const value = parseSingleSection<std::size_t>(secConfig, Sections::kPeersMax, j_))
    {
        peersMax = *value;
    }
    else
    {
        std::optional<std::size_t> peersInMaxOpt{};
        if (getSingleSection(secConfig, Sections::kPeersInMax, strTemp, j_))
        {
            peersInMaxOpt = parseSectionValue<std::size_t>(Sections::kPeersInMax, strTemp);
            if (*peersInMaxOpt > 1000)
            {
                Throw<std::runtime_error>(std::format(
                    "Invalid value specified in [{}] section; the value must be less or equal than "
                    "1000",
                    Sections::kPeersInMax));
            }
        }

        std::optional<std::size_t> peersOutMaxOpt{};
        if (getSingleSection(secConfig, Sections::kPeersOutMax, strTemp, j_))
        {
            peersOutMaxOpt = parseSectionValue<std::size_t>(Sections::kPeersOutMax, strTemp);
            if (*peersOutMaxOpt < 10 || *peersOutMaxOpt > 1000)
            {
                Throw<std::runtime_error>(std::format(
                    "Invalid value specified in [{}] section; the value must be in range 10-1000",
                    Sections::kPeersOutMax));
            }
        }

        // If one section is configured, the other must be configured too.
        if ((peersInMaxOpt && !peersOutMaxOpt) || (peersOutMaxOpt && !peersInMaxOpt))
        {
            Throw<std::runtime_error>(std::format(
                "Both sections [{}] and [{}] must be configured",
                Sections::kPeersInMax,
                Sections::kPeersOutMax));
        }

        if (peersInMaxOpt && peersOutMaxOpt)
        {
            peersInMax = *peersInMaxOpt;
            peersOutMax = *peersOutMaxOpt;
        }
    }

    if (getSingleSection(secConfig, Sections::kNodeSize, strTemp, j_))
    {
        if (boost::iequals(strTemp, "tiny"))
        {
            nodeSize = 0;
        }
        else if (boost::iequals(strTemp, "small"))
        {
            nodeSize = 1;
        }
        else if (boost::iequals(strTemp, "medium"))
        {
            nodeSize = 2;
        }
        else if (boost::iequals(strTemp, "large"))
        {
            nodeSize = 3;
        }
        else if (boost::iequals(strTemp, "huge"))
        {
            nodeSize = 4;
        }
        else
        {
            nodeSize = std::min<std::size_t>(
                kMaxNodeSize, parseSectionValue<std::size_t>(Sections::kNodeSize, strTemp));
        }
    }

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kSigningSupport, j_))
        signingEnabled_ = *value;

    if (auto const s = getIniFileSection(secConfig, Sections::kDisabledPublicRpcs))
        disabledPublicRpcs_.insert_range(*s);

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kElbSupport, j_))
        elbSupport = *value;

    if (getSingleSection(secConfig, Sections::kLocalLoadFeeUpdates, strTemp, j_) &&
        !beast::lexicalCastChecked(localLoadFeeUpdatesEnabled, strTemp))
    {
        Throw<std::runtime_error>(std::format(
            "Invalid value in [{}]: must be 0, 1, true or false.", Sections::kLocalLoadFeeUpdates));
    }

    getSingleSection(secConfig, Sections::kSslVerifyFile, sslVerifyFile, j_);
    getSingleSection(secConfig, Sections::kSslVerifyDir, sslVerifyDir, j_);

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kSslVerify, j_))
        sslVerify = *value;

    if (getSingleSection(secConfig, Sections::kRelayValidations, strTemp, j_))
    {
        if (boost::iequals(strTemp, "all"))
        {
            relayUntrustedValidations = 1;
        }
        else if (boost::iequals(strTemp, "trusted"))
        {
            relayUntrustedValidations = 0;
        }
        else if (boost::iequals(strTemp, "drop_untrusted"))
        {
            relayUntrustedValidations = -1;
        }
        else
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value specified in [{}] section", Sections::kRelayValidations));
        }
    }

    if (getSingleSection(secConfig, Sections::kRelayProposals, strTemp, j_))
    {
        if (boost::iequals(strTemp, "all"))
        {
            relayUntrustedProposals = 1;
        }
        else if (boost::iequals(strTemp, "trusted"))
        {
            relayUntrustedProposals = 0;
        }
        else if (boost::iequals(strTemp, "drop_untrusted"))
        {
            relayUntrustedProposals = -1;
        }
        else
        {
            Throw<std::runtime_error>(
                std::format("Invalid value specified in [{}] section", Sections::kRelayProposals));
        }
    }

    if (exists(Sections::kValidationSeed) && exists(Sections::kValidatorToken))
    {
        Throw<std::runtime_error>(std::format(
            "Cannot have both [{}] and [{}] config sections",
            Sections::kValidationSeed,
            Sections::kValidatorToken));
    }

    if (auto const value = parseSingleSection<std::size_t>(secConfig, Sections::kNetworkQuorum, j_))
        networkQuorum = *value;

    if (getSingleSection(secConfig, Sections::kMaxSubscriptionsPerConnection, strTemp, j_))
    {
        maxSubscriptionsPerConnection =
            parseSectionValue<std::size_t>(Sections::kMaxSubscriptionsPerConnection, strTemp);
    }

    fees = setupFeeVote(section(Sections::kVoting));
    /* [fee_default] is documented in the example config files as useful for
     * things like offline transaction signing. Until that's completely
     * deprecated, allow it to override the [voting] section. */
    if (getSingleSection(secConfig, Sections::kFeeDefault, strTemp, j_))
    {
        // The unsigned parse rejects a negative fee. An XRPAmount holds a
        // signed count of drops, so a larger value is rejected too.
        auto const drops = parseSectionValue<std::uint64_t>(Sections::kFeeDefault, strTemp);
        if (std::cmp_greater(drops, std::numeric_limits<XRPAmount::value_type>::max()))
            throwInvalidSectionValue(Sections::kFeeDefault, strTemp);

        fees.referenceFee = unsafeCast<XRPAmount::value_type>(drops);
    }

    if (getSingleSection(secConfig, Sections::kLedgerHistory, strTemp, j_))
    {
        if (boost::iequals(strTemp, "full"))
        {
            ledgerHistory = std::numeric_limits<decltype(ledgerHistory)>::max();
        }
        else if (boost::iequals(strTemp, "none"))
        {
            ledgerHistory = 0;
        }
        else
        {
            ledgerHistory = parseSectionValue<std::uint32_t>(Sections::kLedgerHistory, strTemp);
        }
    }

    if (getSingleSection(secConfig, Sections::kFetchDepth, strTemp, j_))
    {
        if (boost::iequals(strTemp, "none"))
        {
            fetchDepth = 0;
        }
        else if (boost::iequals(strTemp, "full"))
        {
            fetchDepth = std::numeric_limits<decltype(fetchDepth)>::max();
        }
        else
        {
            fetchDepth = parseSectionValue<std::uint32_t>(Sections::kFetchDepth, strTemp);
        }

        fetchDepth = std::max<uint32_t>(fetchDepth, 10);
    }

    // By default, validators don't have pathfinding enabled, unless it is
    // explicitly requested by the server's admin.
    if (exists(Sections::kValidationSeed) || exists(Sections::kValidatorToken))
        pathSearchMax = 0;

    if (auto const value = parseSingleSection<int>(secConfig, Sections::kPathSearchOld, j_))
        pathSearchOld = *value;
    if (auto const value = parseSingleSection<int>(secConfig, Sections::kPathSearch, j_))
        pathSearch = *value;
    if (auto const value = parseSingleSection<int>(secConfig, Sections::kPathSearchFast, j_))
        pathSearchFast = *value;
    if (auto const value = parseSingleSection<int>(secConfig, Sections::kPathSearchMax, j_))
        pathSearchMax = *value;

    if (getSingleSection(secConfig, Sections::kDebugLogfile, strTemp, j_))
        debugLogfile_ = strTemp;

    if (getSingleSection(secConfig, Sections::kSweepInterval, strTemp, j_))
    {
        sweepInterval = parseSectionValue<int>(Sections::kSweepInterval, strTemp);

        if (sweepInterval < 10 || sweepInterval > 600)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}: must be between 10 and 600 inclusive", Sections::kSweepInterval));
        }
    }

    if (auto const value = parseSingleSection<int>(secConfig, Sections::kWorkers, j_))
    {
        workers = *value;

        if (workers < 1 || workers > 1024)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}: must be between 1 and 1024 inclusive.", Sections::kWorkers));
        }
    }

    if (auto const value = parseSingleSection<int>(secConfig, Sections::kIoWorkers, j_))
    {
        ioWorkers = *value;

        if (ioWorkers < 1 || ioWorkers > 1024)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}: must be between 1 and 1024 inclusive.", Sections::kIoWorkers));
        }
    }

    if (auto const value = parseSingleSection<int>(secConfig, Sections::kPrefetchWorkers, j_))
    {
        prefetchWorkers = *value;

        if (prefetchWorkers < 1 || prefetchWorkers > 1024)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}: must be between 1 and 1024 inclusive.", Sections::kPrefetchWorkers));
        }
    }

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kCompression, j_))
        compression = *value;

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kLedgerReplay, j_))
        ledgerReplay = *value;

    if (exists(Sections::kLedgerBuild))
    {
        auto const sec = section(Sections::kLedgerBuild);

        try
        {
            if (auto val = sec.get(Keys::kMaxCachedItems))
                ledgerBuildEntryCacheMaxEntries = beast::lexicalCastThrow<std::size_t>(*val);
        }
        catch (...)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value '{}' in {}: must be of the form '<number>' representing a count "
                "of ledger entries.",
                Keys::kMaxCachedItems,
                Sections::kLedgerBuild));
        }

        if (ledgerBuildEntryCacheMaxEntries &&
            *ledgerBuildEntryCacheMaxEntries > kMaxLedgerBuildEntryCacheMaxEntries)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value '{}' in {}: the count must be between 0 and {}, inclusive. 0 "
                "turns the cache off.",
                Keys::kMaxCachedItems,
                Sections::kLedgerBuild,
                kMaxLedgerBuildEntryCacheMaxEntries));
        }
    }

    if (exists(Sections::kReduceRelay))
    {
        auto const sec = section(Sections::kReduceRelay);

        /**
         * //////////////////  !!TEMPORARY CODE BLOCK!! ////////////////////////
         */
        // vp_enable config option is deprecated by vp_base_squelch_enable    //
        // This option is kept for backwards compatibility. When squelching   //
        // is the default algorithm, it must be replaced with:                //
        //  VP_REDUCE_RELAY_BASE_SQUELCH_ENABLE =                             //
        //  sec.value_or("vp_base_squelch_enable", true);                     //
        if (sec.exists(Keys::kVpBaseSquelchEnable) && sec.exists(Keys::kVpEnable))
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {} cannot specify both vp_base_squelch_enable and vp_enable options. "
                "vp_enable was deprecated and replaced by vp_base_squelch_enable",
                Sections::kReduceRelay));
        }

        if (sec.exists(Keys::kVpBaseSquelchEnable))
        {
            vpReduceRelayBaseSquelchEnable = sec.valueOr(Keys::kVpBaseSquelchEnable, false);
        }
        else if (sec.exists(Keys::kVpEnable))
        {
            vpReduceRelayBaseSquelchEnable = sec.valueOr(Keys::kVpEnable, false);
        }
        else
        {
            vpReduceRelayBaseSquelchEnable = false;
        }
        /**
         * //////////////  !!END OF TEMPORARY CODE BLOCK!! /////////////////////
         */

        /**
         * //////////////////  !!TEMPORARY CODE BLOCK!! ///////////////////////
         */
        // Temporary squelching config for the peers selected as a source of //
        // validator messages. The config must be removed once squelching is //
        // made the default routing algorithm.                               //
        vpReduceRelaySquelchMaxSelectedPeers = sec.valueOr(Keys::kVpBaseSquelchMaxSelectedPeers, 5);
        if (vpReduceRelaySquelchMaxSelectedPeers < 3)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {} vp_base_squelch_max_selected_peers must be greater than or equal to 3",
                Sections::kReduceRelay));
        }
        /**
         * //////////////  !!END OF TEMPORARY CODE BLOCK!! /////////////////////
         */

        txReduceRelayEnable = sec.valueOr(Keys::kTxEnable, false);
        txReduceRelayMetrics = sec.valueOr(Keys::kTxMetrics, false);
        txReduceRelayMinPeers = sec.valueOr(Keys::kTxMinPeers, 20);
        txRelayPercentage = sec.valueOr(Keys::kTxRelayPercentage, 25);
        if (txRelayPercentage < 10 || txRelayPercentage > 100 || txReduceRelayMinPeers < 10)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}, tx_min_peers must be greater than or equal to 10, tx_relay_percentage "
                "must be greater than or equal to 10 and less than or equal to 100",
                Sections::kReduceRelay));
        }
    }

    if (getSingleSection(secConfig, Sections::kMaxTransactions, strTemp, j_))
    {
        maxTransactions = std::clamp(
            parseSectionValue<int>(Sections::kMaxTransactions, strTemp),
            kMinJobQueueTx,
            kMaxJobQueueTx);
    }

    if (getSingleSection(secConfig, Sections::kServerDomain, strTemp, j_))
    {
        if (!isProperlyFormedTomlDomain(strTemp))
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}: the domain name does not appear to meet the requirements.",
                Sections::kServerDomain));
        }

        serverDomain = strTemp;
    }

    if (exists(Sections::kOverlay))
    {
        auto const sec = section(Sections::kOverlay);

        using namespace std::chrono;

        try
        {
            if (auto val = sec.get(Keys::kMaxUnknownTime))
                maxUnknownTime = seconds{beast::lexicalCastThrow<std::uint32_t>(*val)};
        }
        catch (...)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value 'max_unknown_time' in {}: must be of the form '<number>' "
                "representing seconds.",
                Sections::kOverlay));
        }

        if (maxUnknownTime < seconds{300} || maxUnknownTime > seconds{1800})
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value 'max_unknown_time' in {}: the time must be between 300 and 1800 "
                "seconds, inclusive.",
                Sections::kOverlay));
        }

        try
        {
            if (auto val = sec.get(Keys::kMaxDivergedTime))
                maxDivergedTime = seconds{beast::lexicalCastThrow<std::uint32_t>(*val)};
        }
        catch (...)
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value 'max_diverged_time' in {}: must be of the form '<number>' "
                "representing seconds.",
                Sections::kOverlay));
        }

        if (maxDivergedTime < seconds{60} || maxDivergedTime > seconds{900})
        {
            Throw<std::runtime_error>(std::format(
                "Invalid value 'max_diverged_time' in {}: the time must be between 60 and 900 "
                "seconds, inclusive.",
                Sections::kOverlay));
        }

        // Both manifest counts parse and validate identically, so read them
        // the same way. Returns nullopt when the key is absent, leaving the
        // built-in default in effect at the use site.
        auto const manifestCount = [&sec](char const* key) -> std::optional<std::size_t> {
            std::optional<std::size_t> count;

            try
            {
                if (auto val = sec.get(key))
                    count = beast::lexicalCastThrow<std::size_t>(*val);
            }
            catch (...)
            {
                Throw<std::runtime_error>(std::format(
                    "Invalid value '{}' in {}: must be of the form '<number>' representing a count "
                    "of manifests.",
                    key,
                    Sections::kOverlay));
            }

            if (count && (*count < kMinManifestCount || *count > kMaxManifestCount))
            {
                Throw<std::runtime_error>(std::format(
                    "Invalid value '{}' in {}: the count must be between {} and {}, inclusive.",
                    key,
                    Sections::kOverlay,
                    kMinManifestCount,
                    kMaxManifestCount));
            }

            return count;
        };

        maxUntrustedCount = manifestCount(Keys::kMaxUntrustedCount);
        maxTrustedCount = manifestCount(Keys::kMaxTrustedCount);
    }

    if (getSingleSection(secConfig, Sections::kAmendmentMajorityTime, strTemp, j_))
    {
        using namespace std::chrono;
        boost::regex const re(R"(^\s*(\d+)\s*(minutes|hours|days|weeks)\s*(\s+.*)?$)");
        boost::smatch match;
        if (!boost::regex_match(strTemp, match, re))
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}, must be: [0-9]+ [minutes|hours|days|weeks]",
                Sections::kAmendmentMajorityTime));
        }

        auto const duration =
            parseSectionValue<std::uint32_t>(Sections::kAmendmentMajorityTime, match[1].str());

        if (boost::iequals(match[2], "minutes"))
        {
            amendmentMajorityTime = minutes(duration);
        }
        else if (boost::iequals(match[2], "hours"))
        {
            amendmentMajorityTime = hours(duration);
        }
        else if (boost::iequals(match[2], "days"))
        {
            amendmentMajorityTime = Days(duration);
        }
        else if (boost::iequals(match[2], "weeks"))
        {
            amendmentMajorityTime = Weeks(duration);
        }

        if (amendmentMajorityTime < minutes(15))
        {
            Throw<std::runtime_error>(std::format(
                "Invalid {}, the minimum amount of time an amendment must hold a majority is 15 "
                "minutes",
                Sections::kAmendmentMajorityTime));
        }
    }

    if (auto const value = parseSingleSection<bool>(secConfig, Sections::kBetaRpcApi, j_))
        betaRpcApi = *value;

    // Standalone mode does not load the trusted validator configuration.
    if (!runStandalone_)
    {
        // If a file was explicitly specified, then throw if the
        // path is malformed or if the file does not exist or is
        // not a file.
        // If the specified file is not an absolute path, then look
        // for it in the same directory as the config file.
        // If no path was specified, then look for validators.txt
        // in the same directory as the config file, but don't complain
        // if we can't find it.
        std::filesystem::path validatorsFile;

        if (getSingleSection(secConfig, Sections::kValidatorsFile, strTemp, j_))
        {
            validatorsFile = strTemp;

            if (validatorsFile.empty())
            {
                Throw<std::runtime_error>(
                    std::format("Invalid path specified in [{}]", Sections::kValidatorsFile));
            }

            if (!validatorsFile.is_absolute() && !configDir.empty())
                validatorsFile = configDir / validatorsFile;

            if (!std::filesystem::exists(validatorsFile))
            {
                Throw<std::runtime_error>(std::format(
                    "The file specified in [{}] does not exist: {}",
                    Sections::kValidatorsFile,
                    validatorsFile.string()));
            }
            if (!std::filesystem::is_regular_file(validatorsFile) &&
                !std::filesystem::is_symlink(validatorsFile))
            {
                Throw<std::runtime_error>(std::format(
                    "Invalid file specified in [{}]: {}",
                    Sections::kValidatorsFile,
                    validatorsFile.string()));
            }
        }
        else if (!configDir.empty())
        {
            validatorsFile = configDir / kValidatorsFileName;

            if (!validatorsFile.empty())
            {
                if (!std::filesystem::exists(validatorsFile) ||
                    (!std::filesystem::is_regular_file(validatorsFile) &&
                     !std::filesystem::is_symlink(validatorsFile)))
                {
                    validatorsFile.clear();
                }
            }
        }

        if (!validatorsFile.empty() && std::filesystem::exists(validatorsFile) &&
            (std::filesystem::is_regular_file(validatorsFile) ||
             std::filesystem::is_symlink(validatorsFile)))
        {
            std::error_code ec;
            auto const data = getFileContents(ec, validatorsFile);
            if (ec)
            {
                Throw<std::runtime_error>(std::format(
                    "Failed to read '{}': {} (error {})",
                    validatorsFile.string(),
                    ec.message(),
                    ec.value()));
            }

            auto iniFile = parseIniFile(data, true);

            auto entries = getIniFileSection(iniFile, Sections::kValidators);

            if (entries != nullptr)
                section(Sections::kValidators).append(*entries);

            auto valKeyEntries = getIniFileSection(iniFile, Sections::kValidatorKeys);

            if (valKeyEntries != nullptr)
                section(Sections::kValidatorKeys).append(*valKeyEntries);

            auto valSiteEntries = getIniFileSection(iniFile, Sections::kValidatorListSites);

            if (valSiteEntries != nullptr)
                section(Sections::kValidatorListSites).append(*valSiteEntries);

            auto valListKeys = getIniFileSection(iniFile, Sections::kValidatorListKeys);

            if (valListKeys != nullptr)
                section(Sections::kValidatorListKeys).append(*valListKeys);

            auto valListThreshold = getIniFileSection(iniFile, Sections::kValidatorListThreshold);

            if (valListThreshold != nullptr)
                section(Sections::kValidatorListThreshold).append(*valListThreshold);

            if ((entries == nullptr) && (valKeyEntries == nullptr) && (valListKeys == nullptr))
            {
                Throw<std::runtime_error>(std::format(
                    "The file specified in [{}] does not contain a [{}], [{}] or [{}] section: {}",
                    Sections::kValidatorsFile,
                    Sections::kValidators,
                    Sections::kValidatorKeys,
                    Sections::kValidatorListKeys,
                    validatorsFile.string()));
            }
        }

        validatorListThreshold = [&] -> std::optional<std::size_t> {
            auto const& listThreshold = section(Sections::kValidatorListThreshold);
            if (listThreshold.lines().empty())
            {
                return std::nullopt;
            }
            if (listThreshold.values().size() == 1)
            {
                auto const strTemp = listThreshold.values()[0];
                auto const listThreshold =
                    parseSectionValue<std::size_t>(Sections::kValidatorListThreshold, strTemp);
                if (listThreshold == 0)
                {
                    return std::nullopt;  // Zero asks for the computed threshold.
                }
                if (listThreshold > section(Sections::kValidatorListKeys).values().size())
                {
                    Throw<std::runtime_error>(std::format(
                        "Value in config section [{}] exceeds the number of configured list keys",
                        Sections::kValidatorListThreshold));
                }
                return listThreshold;
            }

            Throw<std::runtime_error>(std::format(
                "Config section [{}] should contain single value only",
                Sections::kValidatorListThreshold));
        }();

        // Consolidate [validator_keys] and [validators]
        section(Sections::kValidators).append(section(Sections::kValidatorKeys).lines());

        if (!section(Sections::kValidatorListSites).lines().empty() &&
            section(Sections::kValidatorListKeys).lines().empty())
        {
            Throw<std::runtime_error>(
                std::format("[{}] config section is missing", Sections::kValidatorListKeys));
        }
    }

    {
        auto const part = section(Sections::kFeatures);
        for (auto const& s : part.values())
        {
            if (auto const f = getRegisteredFeature(s))
            {
                features.insert(*f);
            }
            else
            {
                Throw<std::runtime_error>(std::format("Unknown feature: {}  in config file.", s));
            }
        }
    }

    // This doesn't properly belong here, but check to make sure that the
    // value specified for network_quorum is achievable:
    {
        auto pm = peersMax;

        // FIXME this apparently magic value is actually defined as a constant
        //       elsewhere (see defaultMaxPeers) but we handle this check here.
        if (pm == 0)
            pm = 21;

        if (networkQuorum > pm)
        {
            Throw<std::runtime_error>(
                "The minimum number of required peers (network_quorum) exceeds "
                "the maximum number of allowed peers (peers_max)");
        }
    }
}

std::filesystem::path
Config::getDebugLogFile() const
{
    auto logFile = debugLogfile_;

    if (!logFile.empty() && !logFile.is_absolute())
    {
        // Unless an absolute path for the log file is specified, the
        // path is relative to the config file directory.
        logFile = std::filesystem::absolute(configDir / logFile);
    }

    if (!logFile.empty())
    {
        auto const logDir = logFile.parent_path();

        if (!std::filesystem::is_directory(logDir))
        {
            std::error_code ec;
            std::filesystem::create_directories(logDir, ec);

            // If we fail, we warn but continue so that the calling code can
            // decide how to handle this situation.
            if (ec)
            {
                std::cerr << "Unable to create log file path " << logDir << ": " << ec.message()
                          << '\n';
            }
        }
    }

    return logFile;
}

int
Config::getValueFor(SizedItem item, std::optional<std::size_t> node) const
{
    auto const index = static_cast<std::underlying_type_t<SizedItem>>(item);
    XRPL_ASSERT(index < kSizedItems.size(), "xrpl::Config::getValueFor : valid index input");
    XRPL_ASSERT(!node || *node <= kMaxNodeSize, "xrpl::Config::getValueFor : unset or valid node");
    return kSizedItems.at(index).second.at(node.value_or(nodeSize));
}

FeeSetup
setupFeeVote(Section const& section)
{
    FeeSetup setup;
    {
        std::uint64_t temp = 0;
        if (set(temp, Keys::kReferenceFee, section) &&
            temp <= std::numeric_limits<XRPAmount::value_type>::max())
            setup.referenceFee = temp;
    }
    {
        std::uint32_t temp = 0;
        if (set(temp, Keys::kAccountReserve, section))
            setup.accountReserve = temp;
        if (set(temp, Keys::kOwnerReserve, section))
            setup.ownerReserve = temp;
    }
    {
        // Signed, so a negative value is refused rather than wrapping.
        std::int64_t temp = 0;
        if (set(temp, Keys::kGasLimit, section) && temp >= 0 && temp <= kMaxGasLimit)
            setup.gasLimit = static_cast<std::uint32_t>(temp);
        if (set(temp, Keys::kBytecodeSizeLimit, section) && temp >= 0 &&
            temp <= kMaxBytecodeSizeLimit)
            setup.bytecodeSizeLimit = static_cast<std::uint32_t>(temp);
        if (set(temp, Keys::kGasPrice, section) && temp >= kMinGasPrice &&
            temp <= std::numeric_limits<std::uint32_t>::max())
            setup.gasPrice = static_cast<std::uint32_t>(temp);
    }
    return setup;
}

DatabaseCon::Setup
setupDatabaseCon(Config const& c, std::optional<beast::Journal> j)
{
    DatabaseCon::Setup setup;

    setup.startUp = c.startUp;
    setup.standAlone = c.standalone();
    setup.dataDir = c.legacy(Sections::kDatabasePath);
    if (!setup.standAlone && setup.dataDir.empty())
    {
        Throw<std::runtime_error>("database_path must be set.");
    }

    if (!setup.globalPragma)
    {
        auto const& sqlite = c.section(Sections::kSqlite);
        auto result = std::make_unique<std::vector<std::string>>();
        result->reserve(3);

        // defaults
        std::string safetyLevel;
        std::string journalMode = "wal";
        std::string synchronous = "normal";
        std::string tempStore = "file";
        bool showRiskWarning = false;

        if (set(safetyLevel, "safety_level", sqlite))
        {
            if (boost::iequals(safetyLevel, "low"))
            {
                // low safety defaults
                journalMode = "memory";
                synchronous = "off";
                tempStore = "memory";
                showRiskWarning = true;
            }
            else if (!boost::iequals(safetyLevel, "high"))
            {
                Throw<std::runtime_error>(
                    std::format("Invalid safety_level value: {}", safetyLevel));
            }
        }

        {
            // #journal_mode Valid values : delete, truncate, persist,
            // memory, wal, off
            if (set(journalMode, "journal_mode", sqlite) && !safetyLevel.empty())
            {
                Throw<std::runtime_error>(
                    "Configuration file may not define both "
                    "\"safety_level\" and \"journal_mode\"");
            }
            bool const higherRisk =
                boost::iequals(journalMode, "memory") || boost::iequals(journalMode, "off");
            showRiskWarning = showRiskWarning || higherRisk;
            if (higherRisk || boost::iequals(journalMode, "delete") ||
                boost::iequals(journalMode, "truncate") || boost::iequals(journalMode, "persist") ||
                boost::iequals(journalMode, "wal"))
            {
                result->emplace_back(commonDbPragmaJournal(journalMode));
            }
            else
            {
                Throw<std::runtime_error>(
                    std::format("Invalid journal_mode value: {}", journalMode));
            }
        }

        {
            // #synchronous Valid values : off, normal, full, extra
            if (set(synchronous, "synchronous", sqlite) && !safetyLevel.empty())
            {
                Throw<std::runtime_error>(
                    "Configuration file may not define both "
                    "\"safety_level\" and \"synchronous\"");
            }
            bool const higherRisk = boost::iequals(synchronous, "off");
            showRiskWarning = showRiskWarning || higherRisk;
            if (higherRisk || boost::iequals(synchronous, "normal") ||
                boost::iequals(synchronous, "full") || boost::iequals(synchronous, "extra"))
            {
                result->emplace_back(commonDbPragmaSync(synchronous));
            }
            else
            {
                Throw<std::runtime_error>(
                    std::format("Invalid synchronous value: {}", synchronous));
            }
        }

        {
            // #temp_store Valid values : default, file, memory
            if (set(tempStore, "temp_store", sqlite) && !safetyLevel.empty())
            {
                Throw<std::runtime_error>(
                    "Configuration file may not define both "
                    "\"safety_level\" and \"temp_store\"");
            }
            bool const higherRisk = boost::iequals(tempStore, "memory");
            showRiskWarning = showRiskWarning || higherRisk;
            if (higherRisk || boost::iequals(tempStore, "default") ||
                boost::iequals(tempStore, "file"))
            {
                result->emplace_back(commonDbPragmaTemp(tempStore));
            }
            else
            {
                Throw<std::runtime_error>(std::format("Invalid temp_store value: {}", tempStore));
            }
        }

        if (showRiskWarning && j && c.ledgerHistory > kSqliteTuningCutoff)
        {
            JLOG(j->warn()) << "reducing the data integrity guarantees from the "
                               "default [sqlite] behavior is not recommended for "
                               "nodes storing large amounts of history, because of the "
                               "difficulty inherent in rebuilding corrupted data.";
        }
        XRPL_ASSERT(
            result->size() == 3, "xrpl::setup_DatabaseCon::globalPragma : result size is 3");
        setup.globalPragma = std::move(result);
    }
    setup.useGlobalPragma = true;

    auto const setPragma = [](std::string& pragma, std::string const& key, int64_t value) {
        pragma = "PRAGMA " + key + "=" + std::to_string(value) + ";";
    };

    // Lgr Pragma
    setPragma(setup.lgrPragma[0], "journal_size_limit", 1582080);

    // TX Pragma
    int64_t pageSize = 4096;
    int64_t journalSizeLimit = 1582080;
    if (c.exists(Sections::kSqlite))
    {
        auto& s = c.section(Sections::kSqlite);
        set(journalSizeLimit, Keys::kJournalSizeLimit, s);
        set(pageSize, Keys::kPageSize, s);
        if (pageSize < 512 || pageSize > 65536)
            Throw<std::runtime_error>("Invalid page_size. Must be between 512 and 65536.");

        if ((pageSize & (pageSize - 1)) != 0)
            Throw<std::runtime_error>("Invalid page_size. Must be a power of 2.");
    }

    setPragma(setup.txPragma[0], "page_size", pageSize);
    setPragma(setup.txPragma[1], "journal_size_limit", journalSizeLimit);
    setPragma(setup.txPragma[2], "max_page_count", 4294967294);
    setPragma(setup.txPragma[3], "mmap_size", 17179869184);

    return setup;
}
}  // namespace xrpl
