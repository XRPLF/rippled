#include <test/jtx/TestSuite.h>
#include <test/unit_test/FileDirGuard.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/SystemParameters.h>  // IWYU pragma: keep
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/server/Port.h>

#include <boost/lexical_cast/bad_lexical_cast.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <ostream>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl {
namespace detail {
std::string
configContents(std::string const& dbPath, std::string const& validatorsFile)
{
    static constexpr char const* kConfigContentsTemplate = R"xrpldConfig(
[server]
port_rpc
port_peer
port_wss_admin

[port_rpc]
port = 5005
ip = 127.0.0.1
admin = 127.0.0.1, ::1
protocol = https

[port_peer]
port = 51235
ip = 0.0.0.0
protocol = peer

[port_wss_admin]
port = 6006
ip = 127.0.0.1
admin = 127.0.0.1
protocol = wss

#[port_ws_public]
#port = 5005
#ip = 127.0.0.1
#protocol = wss

#-------------------------------------------------------------------------------

[node_size]
medium

# This is primary persistent datastore for xrpld.  This includes transaction
# metadata, account states, and ledger headers.  Helpful information can be
# found on https://xrpl.org/capacity-planning.html#node-db-type
# delete old ledgers while maintaining at least 2000. Do not require an
# external administrative command to initiate deletion.
[node_db]
type=memory
path=/Users/dummy/xrpld/config/db/rocksdb
open_files=2000
filter_bits=12
cache_mb=256
file_size_mb=8
file_size_mult=2

{}

{}

# This needs to be an absolute directory reference, not a relative one.
# Modify this value as required.
[debug_logfile]
/Users/dummy/xrpld/config/log/debug.log

[sntp_servers]
time.windows.com
time.apple.com
time.nist.gov
pool.ntp.org

# Where to find some other servers speaking the XRPL protocol.
#
[ips]
r.ripple.com 51235

# Turn down default logging to save disk space in the long run.
# Valid values here are trace, debug, info, warning, error, and fatal
[rpc_startup]
{{ "command": "log_level", "severity": "warning" }}

# Defaults to 1 ("yes") so that certificates will be validated. To allow the use
# of self-signed certificates for development or internal use, set to 0 ("no").
[ssl_verify]
0

[sqdb]
backend=sqlite
)xrpldConfig";

    std::string dbPathSection = dbPath.empty() ? "" : "[database_path]\n" + dbPath;
    std::string valFileSection =
        validatorsFile.empty() ? "" : "[validators_file]\n" + validatorsFile;
    return std::format(kConfigContentsTemplate, dbPathSection, valFileSection);
}

// setenv and unsetenv are POSIX only, and MSVC does not have them.
#ifndef _MSC_VER

/**
 * Read an environment variable into a value the caller owns.
 *
 * The value is copied, because POSIX allows a later `setenv` to release the
 * string `getenv` returned.
 *
 * @param name Name of the environment variable to read.
 * @return The value, or std::nullopt when the variable is not set.
 */
[[nodiscard]] std::optional<std::string>
envVar(char const* name)
{
    if (char const* const value = std::getenv(name); value != nullptr)
        return std::string{value};

    return std::nullopt;
}

/**
 * Set an environment variable and restore its previous value when done.
 */
class EnvVarGuard
{
private:
    std::string const name_;
    std::optional<std::string> const saved_;

    /**
     * Give an environment variable a value, or remove it.
     *
     * @param name Name of the environment variable to write.
     * @param value Value to set, or std::nullopt to remove the variable.
     */
    static void
    apply(char const* name, std::optional<std::string> const& value) noexcept
    {
        if (value)
        {
            setenv(name, value->c_str(), 1);
        }
        else
        {
            unsetenv(name);
        }
    }

public:
    /**
     * Save the variable's current value, then write the given one.
     *
     * @param name Name of the environment variable to set.
     * @param value Value to set, or std::nullopt to remove the variable.
     */
    [[nodiscard]] EnvVarGuard(char const* name, std::optional<std::string> const& value)
        : name_(name), saved_(envVar(name))
    {
        apply(name_.c_str(), value);
    }

    EnvVarGuard(EnvVarGuard const&) = delete;
    EnvVarGuard&
    operator=(EnvVarGuard const&) = delete;

    /**
     * Restore the value the variable held before construction.
     */
    ~EnvVarGuard()
    {
        apply(name_.c_str(), saved_);
    }
};

#endif  // _MSC_VER

/**
 * Write an xrpld config file and remove when done.
 */
class FileCfgGuard : public xrpl::detail::FileDirGuard
{
private:
    Path dataDir_;

    bool rmDataDir_{false};

    Config config_;

public:
    FileCfgGuard(
        beast::unit_test::Suite& test,
        Path subDir,
        Path const& dbPath,
        Path const& configFile,
        Path const& validatorsFile,
        bool useCounter = true,
        std::string confContents = "")
        : FileDirGuard(
              test,
              std::move(subDir),
              configFile,
              confContents.empty() ? configContents(dbPath.string(), validatorsFile.string())
                                   : confContents,
              useCounter)
        , dataDir_(dbPath)
    {
        if (dbPath.empty())
            dataDir_ = subdir() / Path(Config::kDatabaseDirName);

        rmDataDir_ = !exists(dataDir_);
        config_.setup(
            file_.string(),
            /* bQuiet */ true,
            /* bSilent */ false,
            /* bStandalone */ false);
    }

    [[nodiscard]] Config const&
    config() const
    {
        return config_;
    }

    [[nodiscard]] std::string
    configFile() const
    {
        return file().string();
    }

    [[nodiscard]] bool
    dataDirExists() const
    {
        return std::filesystem::is_directory(dataDir_);
    }

    [[nodiscard]] bool
    configFileExists() const
    {
        return fileExists();
    }

    ~FileCfgGuard()
    {
        try
        {
            using namespace std::filesystem;
            if (rmDataDir_)
                rmDir(dataDir_);
        }
        catch (std::exception& e)
        {
            // if we throw here, just let it die.
            test_.log << "Error in ~FileCfgGuard: " << e.what() << std::endl;
        };
    }
};

std::string
valFileContents()
{
    std::string configContents(R"xrpldConfig(
[validators]
n949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7
n9MD5h24qrQqiyBC8aeqqCWvpiBiYQ3jxSr91uiDvmrkyHRdYLUj
n9L81uNCaPgtUJfaHh89gmdvXKAmSt5Gdsw2g1iPWaPkAHW5Nm4C
n9KiYM9CgngLvtRCQHZwgC2gjpdaZcCcbt3VboxiNFcKuwFVujzS
n9LdgEtkmGB9E2h3K4Vp7iGUaKuq23Zr32ehxiU8FWY7xoxbWTSA

[validator_keys]
nHUhG1PgAG8H8myUENypM35JgfqXAKNQvRVVAFDRzJrny5eZN8d5
nHBu9PTL9dn2GuZtdW4U2WzBwffyX9qsQCd9CNU4Z5YG3PQfViM8
nHUPDdcdb2Y5DZAJne4c2iabFuAP3F34xZUgYQT2NH7qfkdapgnz

[validator_list_sites]
recommended-xrpl-validators.com
more-xrpl-validators.net

[validator_list_keys]
03E74EE14CB525AFBB9F1B7D86CD58ECC4B91452294B42AB4E78F260BD905C091D
030775A669685BD6ABCEBD80385921C7851783D991A8055FD21D2F3966C96F1B56

[validator_list_threshold]
2
)xrpldConfig");
    return configContents;
}

/**
 * Write a validators.txt file and remove when done.
 */
class ValidatorsTxtGuard : public detail::FileDirGuard
{
public:
    ValidatorsTxtGuard(
        beast::unit_test::Suite& test,
        Path subDir,
        Path const& validatorsFileName,
        bool useCounter = true)
        : FileDirGuard(
              test,
              std::move(subDir),
              Path(validatorsFileName.empty() ? Config::kValidatorsFileName : validatorsFileName),
              valFileContents(),
              useCounter)
    {
    }

    [[nodiscard]] bool
    validatorsFileExists() const
    {
        return fileExists();
    }

    [[nodiscard]] std::string
    validatorsFile() const
    {
        return absolute(file()).string();
    }

    ~ValidatorsTxtGuard() = default;
};
}  // namespace detail

class Config_test final : public TestSuite
{
private:
    using Path = std::filesystem::path;

public:
    void
    testLegacy()
    {
        testcase("legacy");

        Config c;

        std::string const toLoad(R"xrpldConfig(
[server]
port_rpc
port_peer
port_wss_admin

[ssl_verify]
0
)xrpldConfig");

        c.loadFromString(toLoad);

        BEAST_EXPECT(c.legacy(Sections::kSslVerify) == "0");
        expectException([&c] {
            [[maybe_unused]] auto const _ = c.legacy(Sections::kServer);
        });  // not a single line

        // set a legacy value
        BEAST_EXPECT(c.legacy("not_in_file").empty());
        c.legacy("not_in_file", "new_value");
        BEAST_EXPECT(c.legacy("not_in_file") == "new_value");
    }
    void
    testConfigFile()
    {
        testcase("config_file");

        using namespace std::filesystem;
        auto const cwd = current_path();

        // Test both config file names.
        std::string_view const configFiles[] = {Config::kConfigFileName, Config::kConfigLegacyName};

        // Config file in current directory.
        for (auto const& configFile : configFiles)
        {
            // Use a temporary directory for testing.
            TempDir const td;
            current_path(td.path());
            Path const f = td.file(std::string{configFile});
            std::ofstream o(f.string());
            o << detail::configContents("", "");
            o.close();

            // Load the config file from the current directory and verify it.
            Config c;
            c.setup("", true, false, true);
            BEAST_EXPECT(c.section(Sections::kDebugLogfile).values().size() == 1);
            BEAST_EXPECT(
                c.section(Sections::kDebugLogfile).values()[0] ==
                "/Users/dummy/xrpld/config/log/debug.log");
        }

        // Config file in HOME or XDG_CONFIG_HOME directory.
#ifndef _MSC_VER
        // Save the values the guards below must put back.
        auto const home = detail::envVar("HOME");
        auto const xdgConfigHome = detail::envVar("XDG_CONFIG_HOME");

        for (auto const& configFile : configFiles)
        {
            // Point the current working directory to a temporary directory, so
            // we don't pick up an actual config file from the repository root.
            TempDir const td;
            current_path(td.path());

            // The XDG config directory is set: the config file must be in a
            // subdirectory named after the system.
            {
                TempDir const tc;

                // The HOME variable is not used when XDG_CONFIG_HOME is set,
                // but must be set. Both guards are declared after tc, so they
                // restore before it is removed.
                detail::EnvVarGuard const homeGuard("HOME", tc.path());
                detail::EnvVarGuard const xdgGuard("XDG_CONFIG_HOME", tc.path());

                // Create the config file in '${XDG_CONFIG_HOME}/[systemName]'.
                Path p = tc.file(systemName());
                create_directory(p);
                p = tc.file(systemName() + "/" + std::string{configFile});
                std::ofstream o(p.string());
                o << detail::configContents("", "");
                o.close();

                // Load the config file from the config directory and verify it.
                Config c;
                c.setup("", true, false, true);
                BEAST_EXPECT(c.section(Sections::kDebugLogfile).values().size() == 1);
                BEAST_EXPECT(
                    c.section(Sections::kDebugLogfile).values()[0] ==
                    "/Users/dummy/xrpld/config/log/debug.log");
            }

            // Both guards are gone: both variables must hold their old values.
            BEAST_EXPECT(detail::envVar("HOME") == home);
            BEAST_EXPECT(detail::envVar("XDG_CONFIG_HOME") == xdgConfigHome);

            // The XDG config directory is not set: the config file must be in a
            // subdirectory named .config followed by the system name.
            {
                TempDir const tc;

                // Both guards are declared after tc, so they restore before it
                // is removed.
                detail::EnvVarGuard const homeGuard("HOME", tc.path());
                detail::EnvVarGuard const xdgGuard("XDG_CONFIG_HOME", std::nullopt);

                // Create the config file in '${HOME}/.config/[systemName]'.
                std::string s = ".config";
                Path p = tc.file(s);
                create_directory(p);
                s += "/" + systemName();
                p = tc.file(s);
                create_directory(p);
                p = tc.file(s + "/" + std::string{configFile});
                std::ofstream o(p.string());
                o << detail::configContents("", "");
                o.close();

                // Load the config file from the config directory and verify it.
                Config c;
                c.setup("", true, false, true);
                BEAST_EXPECT(c.section(Sections::kDebugLogfile).values().size() == 1);
                BEAST_EXPECT(
                    c.section(Sections::kDebugLogfile).values()[0] ==
                    "/Users/dummy/xrpld/config/log/debug.log");
            }

            // Both guards are gone: both variables must hold their old values.
            BEAST_EXPECT(detail::envVar("HOME") == home);
            BEAST_EXPECT(detail::envVar("XDG_CONFIG_HOME") == xdgConfigHome);
        }
#endif  // _MSC_VER

        // Restore the current working directory.
        current_path(cwd);
    }
    void
    testDbPath()
    {
        testcase("database_path");

        using namespace std::filesystem;
        {
            constexpr char const* cc = "[database_path]\n{}\n";

            auto const cwd = current_path();
            Path const dataDirRel("test_data_dir");
            Path const dataDirAbs(cwd / dataDirRel);
            {
                // Dummy test - do we get back what we put in
                Config c;
                c.loadFromString(std::format(cc, dataDirAbs.string()));
                BEAST_EXPECT(c.legacy(Sections::kDatabasePath) == dataDirAbs.string());
            }
            {
                // Rel paths should convert to abs paths
                Config c;
                c.loadFromString(std::format(cc, dataDirRel.string()));
                BEAST_EXPECT(c.legacy(Sections::kDatabasePath) == dataDirAbs.string());
            }
            {
                // No db section.
                // N.B. Config::setup will give database_path a default,
                // load will not.
                Config c;
                c.loadFromString("");
                BEAST_EXPECT(c.legacy(Sections::kDatabasePath).empty());
            }
        }
        {
            // read from file absolute path
            auto const cwd = current_path();
            detail::DirGuard const g0(*this, "test_db");
            Path const dataDirRel("test_data_dir");
            Path const dataDirAbs(cwd / g0.subdir() / dataDirRel);
            detail::FileCfgGuard const g(
                *this, g0.subdir(), dataDirAbs, Config::kConfigFileName, "", false);
            auto const& c(g.config());
            BEAST_EXPECT(g.dataDirExists());
            BEAST_EXPECT(g.configFileExists());
            BEAST_EXPECT(c.legacy(Sections::kDatabasePath) == dataDirAbs.string());
        }
        {
            // read from file relative path
            std::string const dbPath("my_db");
            detail::FileCfgGuard const g(*this, "test_db", dbPath, Config::kConfigFileName, "");
            auto const& c(g.config());
            std::string const nativeDbPath = absolute(Path(dbPath)).string();
            BEAST_EXPECT(g.dataDirExists());
            BEAST_EXPECT(g.configFileExists());
            BEAST_EXPECT(c.legacy(Sections::kDatabasePath) == nativeDbPath);
        }
        {
            // read from file no path
            detail::FileCfgGuard const g(*this, "test_db", "", Config::kConfigFileName, "");
            auto const& c(g.config());
            std::string const nativeDbPath =
                absolute(g.subdir() / Path(Config::kDatabaseDirName)).string();
            BEAST_EXPECT(g.dataDirExists());
            BEAST_EXPECT(g.configFileExists());
            BEAST_EXPECT(c.legacy(Sections::kDatabasePath) == nativeDbPath);
        }
    }

    void
    testValidatorKeys()
    {
        testcase("validator keys");

        std::string const validationSeed = "spA4sh1qTvwq92X715tYyGQKmAKfa";

        auto const token =
            "eyJ2YWxpZGF0aW9uX3ByaXZhdGVfa2V5IjoiOWVkNDVmODY2MjQxY2MxOGEyNzQ3Yj"
            "U0Mzg3YzA2MjU5MDc5NzJmNGU3MTkwMjMxZmFhOTM3NDU3ZmE5ZGFmNiIsIm1hbmlm"
            "ZXN0IjoiSkFBQUFBRnhJZTFGdHdtaW12R3RIMmlDY01KcUM5Z1ZGS2lsR2Z3MS92Q3"
            "hIWFhMcGxjMkduTWhBa0UxYWdxWHhCd0R3RGJJRDZPTVNZdU0wRkRBbHBBZ05rOFNL"
            "Rm43TU8yZmRrY3dSUUloQU9uZ3U5c0FLcVhZb3VKK2wyVjBXK3NBT2tWQitaUlM2UF"
            "NobEpBZlVzWGZBaUJzVkpHZXNhYWRPSmMvYUFab2tTMXZ5bUdtVnJsSFBLV1gzWXl3"
            "dTZpbjhIQVNRS1B1Z0JENjdrTWFSRkd2bXBBVEhsR0tKZHZERmxXUFl5NUFxRGVkRn"
            "Y1VEphMncwaTIxZXEzTVl5d0xWSlpuRk9yN0Mwa3cyQWlUelNDakl6ZGl0UTg9In0"
            "=";

        {
            Config c;
            static constexpr char const* kConfigTemplate = R"xrpldConfig(
[validation_seed]
{}

[validator_token]
{}
)xrpldConfig";
            std::string error;
            auto const expectedError =
                "Cannot have both [validation_seed] "
                "and [validator_token] config sections";
            try
            {
                c.loadFromString(std::format(kConfigTemplate, validationSeed, token));
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
    }

    void
    testSingleSection()
    {
        testcase("single-value section");

        auto const load = [](Config& c, std::string const& toLoad) {
            try
            {
                c.loadFromString(toLoad);
            }
            catch (std::runtime_error const& e)
            {
                return std::string(e.what());
            }
            return std::string();
        };

        {
            Config c;
            BEAST_EXPECT(load(c, "[network_id]\n10000\n").empty());
            BEAST_EXPECT(c.networkId == 10000);
        }

        {
            // A header above a commented-out value keeps the default.
            Config c;
            BEAST_EXPECT(load(c, "[network_id]\n# 10000\n").empty());
            BEAST_EXPECT(c.networkId == 0);
        }

        {
            Config c;
            BEAST_EXPECT(
                load(c, "[network_id]\n10000\n[network_id]\n21337\n") ==
                "[network_id] requires exactly one value, not 2");
        }
    }

    void
    testDisabledPublicRpcs()
    {
        testcase("disabled_public_rpcs");

        Config c;
        c.loadFromString("");
        BEAST_EXPECT(c.disabledPublicRpcs().empty());

        c.loadFromString("[disabled_public_rpcs]\ngateway_balances\nsimulate\n");
        BEAST_EXPECT(c.disabledPublicRpcs().contains("gateway_balances"));
        BEAST_EXPECT(c.disabledPublicRpcs().contains("simulate"));
        BEAST_EXPECT(!c.disabledPublicRpcs().contains("account_info"));
    }

    void
    testNetworkID()
    {
        testcase("network id");
        std::string error;
        Config c;
        try
        {
            c.loadFromString(R"xrpldConfig(
[network_id]
main
)xrpldConfig");
        }
        catch (std::runtime_error const& e)
        {
            error = e.what();
        }

        BEAST_EXPECT(error.empty());
        BEAST_EXPECT(c.networkId == 0);

        try
        {
            c.loadFromString(R"xrpldConfig(
)xrpldConfig");
        }
        catch (std::runtime_error const& e)
        {
            error = e.what();
        }

        BEAST_EXPECT(error.empty());
        BEAST_EXPECT(c.networkId == 0);

        try
        {
            c.loadFromString(R"xrpldConfig(
[network_id]
255
)xrpldConfig");
        }
        catch (std::runtime_error const& e)
        {
            error = e.what();
        }

        BEAST_EXPECT(error.empty());
        BEAST_EXPECT(c.networkId == 255);

        try
        {
            c.loadFromString(R"xrpldConfig(
[network_id]
10000
)xrpldConfig");
        }
        catch (std::runtime_error const& e)
        {
            error = e.what();
        }

        BEAST_EXPECT(error.empty());
        BEAST_EXPECT(c.networkId == 10000);
    }

    void
    testValidatorsFile()
    {
        testcase("validators_file");

        using namespace std::filesystem;
        {
            // load should throw for missing specified validators file
            constexpr char const* cc = "[validators_file]\n{}\n";
            std::string error;
            std::string const missingPath = "/no/way/this/path/exists";
            auto const expectedError =
                "The file specified in [validators_file] does not exist: " + missingPath;
            try
            {
                Config c;
                c.loadFromString(std::format(cc, missingPath));
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // load should throw for invalid [validators_file]
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.cfg");
            Path const invalidFile = current_path() / vtg.subdir();
            constexpr char const* cc = "[validators_file]\n{}\n";
            std::string error;
            auto const expectedError =
                "Invalid file specified in [validators_file]: " + invalidFile.string();
            try
            {
                Config c;
                c.loadFromString(std::format(cc, invalidFile.string()));
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // load validators from config into single section
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validators]
n949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7
n9MD5h24qrQqiyBC8aeqqCWvpiBiYQ3jxSr91uiDvmrkyHRdYLUj
n9L81uNCaPgtUJfaHh89gmdvXKAmSt5Gdsw2g1iPWaPkAHW5Nm4C

[validator_keys]
nHUhG1PgAG8H8myUENypM35JgfqXAKNQvRVVAFDRzJrny5eZN8d5
nHBu9PTL9dn2GuZtdW4U2WzBwffyX9qsQCd9CNU4Z5YG3PQfViM8
)xrpldConfig");
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile).empty());
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 5);
            BEAST_EXPECT(c.validatorListThreshold == std::nullopt);
        }
        {
            // load validator list sites and keys from config
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov

[validator_list_keys]
021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801E566

[validator_list_threshold]
1
)xrpldConfig");
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(
                c.section(Sections::kValidatorListSites).values()[0] == "xrpl-validators.com");
            BEAST_EXPECT(
                c.section(Sections::kValidatorListSites).values()[1] ==
                "trust-these-validators.gov");
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 1);
            BEAST_EXPECT(
                c.section(Sections::kValidatorListKeys).values()[0] ==
                "021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801"
                "E566");
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values()[0] == "1");
            BEAST_EXPECT(c.validatorListThreshold == std::size_t(1));
        }
        {
            // load validator list sites and keys from config
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov

[validator_list_keys]
021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801E566

[validator_list_threshold]
0
)xrpldConfig");
            c.loadFromString(toLoad);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(
                c.section(Sections::kValidatorListSites).values()[0] == "xrpl-validators.com");
            BEAST_EXPECT(
                c.section(Sections::kValidatorListSites).values()[1] ==
                "trust-these-validators.gov");
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 1);
            BEAST_EXPECT(
                c.section(Sections::kValidatorListKeys).values()[0] ==
                "021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801"
                "E566");
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values()[0] == "0");
            BEAST_EXPECT(c.validatorListThreshold == std::nullopt);
        }
        {
            // load should throw if [validator_list_threshold] is greater than
            // the number of [validator_list_keys]
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov

[validator_list_keys]
021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801E566

[validator_list_threshold]
2
)xrpldConfig");
            std::string error;
            auto const expectedError =
                "Value in config section [validator_list_threshold] exceeds "
                "the number of configured list keys";
            try
            {
                c.loadFromString(toLoad);
                fail();
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // load should throw if [validator_list_threshold] is malformed
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov

[validator_list_keys]
021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801E566

[validator_list_threshold]
value = 2
)xrpldConfig");
            std::string error;
            auto const expectedError =
                "Config section [validator_list_threshold] should contain "
                "single value only";
            try
            {
                c.loadFromString(toLoad);
                fail();
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // The load throws if [validator_list_threshold] is negative.
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov

[validator_list_keys]
021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801E566

[validator_list_threshold]
-1
)xrpldConfig");
            std::string error;
            auto const expectedError = std::format(
                "Invalid value '-1' in [{}] section", Sections::kValidatorListThreshold);
            try
            {
                c.loadFromString(toLoad);
                fail();
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // load should throw if [validator_list_sites] is configured but
            // [validator_list_keys] is not
            Config c;
            std::string const toLoad(R"xrpldConfig(
[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov
)xrpldConfig");
            std::string error;
            auto const expectedError = "[validator_list_keys] config section is missing";
            try
            {
                c.loadFromString(toLoad);
                fail();
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // load from specified [validators_file] absolute path
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.cfg");
            BEAST_EXPECT(vtg.validatorsFileExists());
            Config c;
            constexpr char const* cc = "[validators_file]\n{}\n";
            c.loadFromString(std::format(cc, vtg.validatorsFile()));
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile) == vtg.validatorsFile());
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 8);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.validatorListThreshold == 2);
        }
        {
            // load from specified [validators_file] file name
            // in config directory
            std::string const valFileName = "validators.txt";
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", valFileName);
            detail::FileCfgGuard const rcg(
                *this, vtg.subdir(), "", Config::kConfigFileName, valFileName, false);
            BEAST_EXPECT(vtg.validatorsFileExists());
            BEAST_EXPECT(rcg.configFileExists());
            auto const& c(rcg.config());
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile) == valFileName);
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 8);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.validatorListThreshold == 2);
        }
        {
            // load from specified [validators_file] relative path
            // to config directory
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.txt");
            auto const valFilePath = ".." / vtg.subdir() / "validators.txt";
            detail::FileCfgGuard const rcg(
                *this, vtg.subdir(), "", Config::kConfigFileName, valFilePath, false);
            BEAST_EXPECT(vtg.validatorsFileExists());
            BEAST_EXPECT(rcg.configFileExists());
            auto const& c(rcg.config());
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile) == valFilePath);
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 8);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.validatorListThreshold == 2);
        }
        {
            // load from validators file in default location
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.txt");
            detail::FileCfgGuard const rcg(
                *this, vtg.subdir(), "", Config::kConfigFileName, "", false);
            BEAST_EXPECT(vtg.validatorsFileExists());
            BEAST_EXPECT(rcg.configFileExists());
            auto const& c(rcg.config());
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile).empty());
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 8);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.validatorListThreshold == 2);
        }
        {
            // load from specified [validators_file] instead
            // of default location
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.cfg");
            BEAST_EXPECT(vtg.validatorsFileExists());
            detail::ValidatorsTxtGuard const vtgDefault(
                *this, vtg.subdir(), "validators.txt", false);
            BEAST_EXPECT(vtgDefault.validatorsFileExists());
            detail::FileCfgGuard const rcg(
                *this, vtg.subdir(), "", Config::kConfigFileName, vtg.validatorsFile(), false);
            BEAST_EXPECT(rcg.configFileExists());
            auto const& c(rcg.config());
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile) == vtg.validatorsFile());
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 8);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 2);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.validatorListThreshold == 2);
        }

        {
            // load validators from both config and validators file
            constexpr char const* cc = R"xrpldConfig(
[validators_file]
{}

[validators]
n949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7
n9MD5h24qrQqiyBC8aeqqCWvpiBiYQ3jxSr91uiDvmrkyHRdYLUj
n9L81uNCaPgtUJfaHh89gmdvXKAmSt5Gdsw2g1iPWaPkAHW5Nm4C
n9KiYM9CgngLvtRCQHZwgC2gjpdaZcCcbt3VboxiNFcKuwFVujzS
n9LdgEtkmGB9E2h3K4Vp7iGUaKuq23Zr32ehxiU8FWY7xoxbWTSA

[validator_keys]
nHB1X37qrniVugfQcuBTAjswphC1drx7QjFFojJPZwKHHnt8kU7v
nHUkAWDR4cB8AgPg7VXMX6et8xRTQb2KJfgv1aBEXozwrawRKgMB

[validator_list_sites]
xrpl-validators.com
trust-these-validators.gov

[validator_list_keys]
021A99A537FDEBC34E4FCA03B39BEADD04299BB19E85097EC92B15A3518801E566
)xrpldConfig";
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.cfg");
            BEAST_EXPECT(vtg.validatorsFileExists());
            Config c;
            c.loadFromString(std::format(cc, vtg.validatorsFile()));
            BEAST_EXPECT(c.legacy(Sections::kValidatorsFile) == vtg.validatorsFile());
            BEAST_EXPECT(c.section(Sections::kValidators).values().size() == 15);
            BEAST_EXPECT(c.section(Sections::kValidatorListSites).values().size() == 4);
            BEAST_EXPECT(c.section(Sections::kValidatorListKeys).values().size() == 3);
            BEAST_EXPECT(c.section(Sections::kValidatorListThreshold).values().size() == 1);
            BEAST_EXPECT(c.validatorListThreshold == 2);
        }
        {
            // load should throw if [validator_list_threshold] is present both
            // in xrpld.cfg and validators file
            constexpr char const* cc = R"xrpldConfig(
[validators_file]
{}

[validator_list_threshold]
1
)xrpldConfig";
            std::string error;
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.cfg");
            BEAST_EXPECT(vtg.validatorsFileExists());
            auto const expectedError =
                "Config section [validator_list_threshold] should contain "
                "single value only";
            try
            {
                Config c;
                c.loadFromString(std::format(cc, vtg.validatorsFile()));
                fail();
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
        {
            // load should throw if [validators], [validator_keys] and
            // [validator_list_keys] are missing from xrpld.cfg and
            // validators file
            Config const c;
            constexpr char const* cc = "[validators_file]\n{}\n";
            std::string error;
            detail::ValidatorsTxtGuard const vtg(*this, "test_cfg", "validators.cfg");
            BEAST_EXPECT(vtg.validatorsFileExists());
            auto const expectedError =
                "The file specified in [validators_file] does not contain a "
                "[validators], [validator_keys] or [validator_list_keys] "
                "section: " +
                vtg.validatorsFile();
            std::ofstream const o(vtg.validatorsFile());
            try
            {
                Config c2;
                c2.loadFromString(std::format(cc, vtg.validatorsFile()));
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(error == expectedError);
        }
    }

    void
    testSetup(bool explicitPath)
    {
        detail::FileCfgGuard const cfg(
            *this, "testSetup", explicitPath ? "test_db" : "", Config::kConfigFileName, "");
        /* FileCfgGuard has a Config object that gets loaded on
            construction, but Config::setup is not reentrant, so we
            need a fresh config for every test case, so ignore it.
        */
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ false,
                /* bSilent */ false,
                /* bStandalone */ false);
            BEAST_EXPECT(!config.quiet());
            BEAST_EXPECT(!config.silent());
            BEAST_EXPECT(!config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 256);
            BEAST_EXPECT(!config.legacy(Sections::kDatabasePath).empty());
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ true,
                /* bSilent */ false,
                /* bStandalone */ false);
            BEAST_EXPECT(config.quiet());
            BEAST_EXPECT(!config.silent());
            BEAST_EXPECT(!config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 256);
            BEAST_EXPECT(!config.legacy(Sections::kDatabasePath).empty());
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ false,
                /* bSilent */ true,
                /* bStandalone */ false);
            BEAST_EXPECT(config.quiet());
            BEAST_EXPECT(config.silent());
            BEAST_EXPECT(!config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 256);
            BEAST_EXPECT(!config.legacy(Sections::kDatabasePath).empty());
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ true,
                /* bSilent */ true,
                /* bStandalone */ false);
            BEAST_EXPECT(config.quiet());
            BEAST_EXPECT(config.silent());
            BEAST_EXPECT(!config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 256);
            BEAST_EXPECT(!config.legacy(Sections::kDatabasePath).empty());
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ false,
                /* bSilent */ false,
                /* bStandalone */ true);
            BEAST_EXPECT(!config.quiet());
            BEAST_EXPECT(!config.silent());
            BEAST_EXPECT(config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 0);
            BEAST_EXPECT(config.legacy(Sections::kDatabasePath).empty() == !explicitPath);
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ true,
                /* bSilent */ false,
                /* bStandalone */ true);
            BEAST_EXPECT(config.quiet());
            BEAST_EXPECT(!config.silent());
            BEAST_EXPECT(config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 0);
            BEAST_EXPECT(config.legacy(Sections::kDatabasePath).empty() == !explicitPath);
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ false,
                /* bSilent */ true,
                /* bStandalone */ true);
            BEAST_EXPECT(config.quiet());
            BEAST_EXPECT(config.silent());
            BEAST_EXPECT(config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 0);
            BEAST_EXPECT(config.legacy(Sections::kDatabasePath).empty() == !explicitPath);
        }
        {
            Config config;
            config.setup(
                cfg.configFile(),
                /*bQuiet*/ true,
                /* bSilent */ true,
                /* bStandalone */ true);
            BEAST_EXPECT(config.quiet());
            BEAST_EXPECT(config.silent());
            BEAST_EXPECT(config.standalone());
            BEAST_EXPECT(config.ledgerHistory == 0);
            BEAST_EXPECT(config.legacy(Sections::kDatabasePath).empty() == !explicitPath);
        }
    }

    void
    testPort()
    {
        detail::FileCfgGuard const cfg(*this, "testPort", "", Config::kConfigFileName, "");
        auto const& conf = cfg.config();
        if (!BEAST_EXPECT(conf.exists(Sections::kPortRpc)))
            return;
        if (!BEAST_EXPECT(conf.exists(Sections::kPortWssAdmin)))
            return;
        ParsedPort rpc;
        if (!unexcept([&] { parsePort(rpc, conf[Sections::kPortRpc], log); }))
            return;
        BEAST_EXPECT(rpc.adminNetsV4.size() + rpc.adminNetsV6.size() == 2);
        ParsedPort wss;
        if (!unexcept([&] { parsePort(wss, conf[Sections::kPortWssAdmin], log); }))
            return;
        BEAST_EXPECT(wss.adminNetsV4.size() + wss.adminNetsV6.size() == 1);
    }

    void
    testZeroPort()
    {
        auto const contents = std::regex_replace(
            detail::configContents("", ""), std::regex(R"(port\s*=\s*\d+)"), "port = 0");

        try
        {
            detail::FileCfgGuard const cfg(
                *this, "testPort", "", Config::kConfigFileName, "", true, contents);
            BEAST_EXPECT(false);
        }
        catch (std::exception const& ex)
        {
            BEAST_EXPECT(
                std::string_view(ex.what()).starts_with("Invalid value '0' for key 'port'"));
        }
    }

    void
    testWhitespace()
    {
        Config cfg;
        /* NOTE: this string includes some explicit
         * space chars in order to verify proper trimming */
        std::string const toLoad(
            R"(
[port_rpc])"
            "\x20"
            R"(
# comment
    # indented comment
)"
            "\x20\x20"
            R"(
[ips])"
            "\x20"
            R"(
r.ripple.com 51235

  [ips_fixed])"
            "\x20\x20"
            R"(
    # COMMENT
    s1.ripple.com 51235
    s2.ripple.com 51235

)");
        cfg.loadFromString(toLoad);
        BEAST_EXPECT(
            cfg.exists(Sections::kPortRpc) && cfg.section(Sections::kPortRpc).lines().empty() &&
            cfg.section(Sections::kPortRpc).values().empty());
        BEAST_EXPECT(
            cfg.exists(Sections::kIps) && cfg.section(Sections::kIps).lines().size() == 1 &&
            cfg.section(Sections::kIps).values().size() == 1);
        BEAST_EXPECT(
            cfg.exists(Sections::kIpsFixed) &&
            cfg.section(Sections::kIpsFixed).lines().size() == 2 &&
            cfg.section(Sections::kIpsFixed).values().size() == 2);
    }

    void
    testColons()
    {
        Config cfg;
        /* NOTE: this string includes some explicit
         * space chars in order to verify proper trimming */
        std::string const toLoad(
            R"(
[port_rpc])"
            "\x20"
            R"(
# comment
    # indented comment
)"
            "\x20\x20"
            R"(
[ips])"
            "\x20"
            R"(
r.ripple.com:51235

  [ips_fixed])"
            "\x20\x20"
            R"(
    # COMMENT
    s1.ripple.com:51235
    s2.ripple.com 51235
    anotherserversansport
    anotherserverwithport:12
    1.1.1.1:1
    1.1.1.1 1
    12.34.12.123:12345
    12.34.12.123 12345
    ::
    2001:db8::
    ::1
    ::1:12345
    [::1]:12345
    2001:db8:3333:4444:5555:6666:7777:8888:12345
    [2001:db8:3333:4444:5555:6666:7777:8888]:1


)");
        cfg.loadFromString(toLoad);
        BEAST_EXPECT(
            cfg.exists(Sections::kPortRpc) && cfg.section(Sections::kPortRpc).lines().empty() &&
            cfg.section(Sections::kPortRpc).values().empty());
        BEAST_EXPECT(
            cfg.exists(Sections::kIps) && cfg.section(Sections::kIps).lines().size() == 1 &&
            cfg.section(Sections::kIps).values().size() == 1);
        BEAST_EXPECT(
            cfg.exists(Sections::kIpsFixed) &&
            cfg.section(Sections::kIpsFixed).lines().size() == 15 &&
            cfg.section(Sections::kIpsFixed).values().size() == 15);
        BEAST_EXPECT(cfg.ips[0] == "r.ripple.com 51235");

        BEAST_EXPECT(cfg.ipsFixed[0] == "s1.ripple.com 51235");
        BEAST_EXPECT(cfg.ipsFixed[1] == "s2.ripple.com 51235");
        BEAST_EXPECT(cfg.ipsFixed[2] == "anotherserversansport");
        BEAST_EXPECT(cfg.ipsFixed[3] == "anotherserverwithport 12");
        BEAST_EXPECT(cfg.ipsFixed[4] == "1.1.1.1 1");
        BEAST_EXPECT(cfg.ipsFixed[5] == "1.1.1.1 1");
        BEAST_EXPECT(cfg.ipsFixed[6] == "12.34.12.123 12345");
        BEAST_EXPECT(cfg.ipsFixed[7] == "12.34.12.123 12345");

        // all ipv6 should be ignored by colon replacer, howsoever formatted
        BEAST_EXPECT(cfg.ipsFixed[8] == "::");
        BEAST_EXPECT(cfg.ipsFixed[9] == "2001:db8::");
        BEAST_EXPECT(cfg.ipsFixed[10] == "::1");
        BEAST_EXPECT(cfg.ipsFixed[11] == "::1:12345");
        BEAST_EXPECT(cfg.ipsFixed[12] == "[::1]:12345");
        BEAST_EXPECT(cfg.ipsFixed[13] == "2001:db8:3333:4444:5555:6666:7777:8888:12345");
        BEAST_EXPECT(cfg.ipsFixed[14] == "[2001:db8:3333:4444:5555:6666:7777:8888]:1");
    }

    void
    testComments()
    {
        struct TestCommentData
        {
            std::string_view line;
            std::string_view field;
            std::string_view expect;
            bool hadComment;
        };

        std::array<TestCommentData, 13> const tests = {
            {
                {
                    .line = "password = aaaa\\#bbbb",
                    .field = "password",
                    .expect = "aaaa#bbbb",
                    .hadComment = false,
                },
                {
                    .line = "password = aaaa#bbbb",
                    .field = "password",
                    .expect = "aaaa",
                    .hadComment = true,
                },
                {
                    .line = "password = aaaa #bbbb",
                    .field = "password",
                    .expect = "aaaa",
                    .hadComment = true,
                },
                // since the value is all comment, this doesn't parse as k=v :
                {
                    .line = "password = #aaaa #bbbb",
                    .field = "",
                    .expect = "password =",
                    .hadComment = true,
                },
                {
                    .line = "password = aaaa\\# #bbbb",
                    .field = "password",
                    .expect = "aaaa#",
                    .hadComment = true,
                },
                {
                    .line = "password = aaaa\\##bbbb",
                    .field = "password",
                    .expect = "aaaa#",
                    .hadComment = true,
                },
                {.line = "aaaa#bbbb", .field = "", .expect = "aaaa", .hadComment = true},
                {.line = "aaaa\\#bbbb", .field = "", .expect = "aaaa#bbbb", .hadComment = false},
                {.line = "aaaa\\##bbbb", .field = "", .expect = "aaaa#", .hadComment = true},
                {.line = "aaaa #bbbb", .field = "", .expect = "aaaa", .hadComment = true},
                {.line = "1 #comment", .field = "", .expect = "1", .hadComment = true},
                {.line = "#whole thing is comment", .field = "", .expect = "", .hadComment = false},
                {
                    .line = "  #whole comment with space",
                    .field = "",
                    .expect = "",
                    .hadComment = false,
                },
            },
        };

        for (auto const& t : tests)
        {
            Section s;
            s.append(std::string(t.line));
            BEAST_EXPECT(s.hadTrailingComments() == t.hadComment);
            if (t.field.empty())
            {
                BEAST_EXPECTS(s.legacy() == t.expect, s.legacy());
            }
            else
            {
                std::string field;
                BEAST_EXPECTS(set(field, std::string(t.field), s), t.line);
                BEAST_EXPECTS(field == t.expect, t.line);
            }
        }

        {
            Section s;
            s.append("online_delete = 3000");
            std::uint32_t od = 0;
            BEAST_EXPECT(set(od, Keys::kOnlineDelete, s));
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            BEAST_EXPECTS(od == 3000, *(s.get<std::string>(Keys::kOnlineDelete)));
        }

        {
            Section s;
            s.append("online_delete = 2000 #my comment on this");
            std::uint32_t od = 0;
            BEAST_EXPECT(set(od, Keys::kOnlineDelete, s));
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            BEAST_EXPECTS(od == 2000, *(s.get<std::string>(Keys::kOnlineDelete)));
        }
    }

    void
    testGetters()
    {
        using namespace std::string_literals;
        Section s{"MySection"};
        s.append("a_string = mystring");
        s.append("positive_int = 2");
        s.append("negative_int = -3");
        s.append("bool_ish = 1");

        {
            auto val1 = "value 1"s;
            BEAST_EXPECT(set(val1, "a_string", s));
            BEAST_EXPECT(val1 == "mystring");

            auto val2 = "value 2"s;
            BEAST_EXPECT(!set(val2, "not_a_key", s));
            BEAST_EXPECT(val2 == "value 2");
            BEAST_EXPECT(!set(val2, "default"s, "not_a_key", s));
            BEAST_EXPECT(val2 == "default");

            auto const val3 = get<std::string>(s, "a_string");
            BEAST_EXPECT(val3 == "mystring");
            auto const val4 = get<std::string>(s, "not_a_key");
            BEAST_EXPECT(val4.empty());
            auto const val5 = get<std::string>(s, "not_a_key", "default");
            BEAST_EXPECT(val5 == "default");

            auto val6 = "value 6"s;
            BEAST_EXPECT(getIfExists(s, "a_string", val6));
            BEAST_EXPECT(val6 == "mystring");

            auto val7 = "value 7"s;
            BEAST_EXPECT(!getIfExists(s, "not_a_key", val7));
            BEAST_EXPECT(val7 == "value 7");
        }

        {
            int val1 = 1;
            BEAST_EXPECT(set(val1, "positive_int", s));
            BEAST_EXPECT(val1 == 2);

            int val2 = 2;
            BEAST_EXPECT(set(val2, "negative_int", s));
            BEAST_EXPECT(val2 == -3);

            int val3 = 3;
            BEAST_EXPECT(!set(val3, "a_string", s));
            BEAST_EXPECT(val3 == 3);

            auto const val4 = get<int>(s, "positive_int");
            BEAST_EXPECT(val4 == 2);
            auto const val5 = get<int>(s, "not_a_key");
            BEAST_EXPECT(val5 == 0);
            auto const val6 = get<int>(s, "not_a_key", 5);
            BEAST_EXPECT(val6 == 5);
            auto const val7 = get<int>(s, "a_string", 6);
            BEAST_EXPECT(val7 == 6);

            int val8 = 8;
            BEAST_EXPECT(getIfExists(s, "positive_int", val8));
            BEAST_EXPECT(val8 == 2);

            auto val9 = 9;
            BEAST_EXPECT(!getIfExists(s, "not_a_key", val9));
            BEAST_EXPECT(val9 == 9);

            auto val10 = 10;
            BEAST_EXPECT(!getIfExists(s, "a_string", val10));
            BEAST_EXPECT(val10 == 10);

            BEAST_EXPECT(s.get<int>("not_a_key") == std::nullopt);
            try
            {
                [[maybe_unused]] auto const _ = s.get<int>("a_string");
                fail();
            }
            catch (boost::bad_lexical_cast&)
            {
                pass();
            }
        }

        {
            bool flag1 = false;
            BEAST_EXPECT(getIfExists(s, "bool_ish", flag1));
            BEAST_EXPECT(flag1 == true);

            bool flag2 = false;
            BEAST_EXPECT(!getIfExists(s, "not_a_key", flag2));
            BEAST_EXPECT(flag2 == false);
        }
    }

    void
    testAmendment()
    {
        testcase("amendment");
        struct ConfigUnit
        {
            std::string unit;
            std::uint32_t numSeconds;
            std::uint32_t configVal;
            bool shouldPass;
        };

        std::vector<ConfigUnit> const units = {
            {.unit = "seconds", .numSeconds = 1, .configVal = 15 * 60, .shouldPass = false},
            {.unit = "minutes", .numSeconds = 60, .configVal = 14, .shouldPass = false},
            {.unit = "minutes", .numSeconds = 60, .configVal = 15, .shouldPass = true},
            {.unit = "hours", .numSeconds = 3600, .configVal = 10, .shouldPass = true},
            {.unit = "days", .numSeconds = 86400, .configVal = 10, .shouldPass = true},
            {.unit = "weeks", .numSeconds = 604800, .configVal = 2, .shouldPass = true},
            {.unit = "months", .numSeconds = 2592000, .configVal = 1, .shouldPass = false},
            {.unit = "years", .numSeconds = 31536000, .configVal = 1, .shouldPass = false},
        };

        std::string space;
        for (auto& [unit, sec, val, shouldPass] : units)
        {
            Config c;
            std::string toLoad(R"xrpldConfig(
[amendment_majority_time]
)xrpldConfig");
            // NOLINTNEXTLINE(performance-inefficient-string-concatenation)
            toLoad += std::to_string(val) + space + unit;
            space = space.empty() ? " " : "";

            try
            {
                c.loadFromString(toLoad);
                if (shouldPass)
                {
                    BEAST_EXPECT(c.amendmentMajorityTime.count() == val * sec);
                }
                else
                {
                    fail();
                }
            }
            catch (std::runtime_error const&)
            {
                if (!shouldPass)
                {
                    pass();
                }
                else
                {
                    fail();
                }
            }
        }
    }

    void
    testOverlay()
    {
        testcase("overlay: unknown time");

        auto const testUnknown = [](std::string value) -> std::optional<std::chrono::seconds> {
            try
            {
                Config c;
                c.loadFromString("[overlay]\nmax_unknown_time=" + value);
                return c.maxUnknownTime;
            }
            catch (std::runtime_error const&)
            {
                return {};
            }
        };

        // Failures
        BEAST_EXPECT(!testUnknown("none"));
        BEAST_EXPECT(!testUnknown("0.5"));
        BEAST_EXPECT(!testUnknown("180 seconds"));
        BEAST_EXPECT(!testUnknown("9 minutes"));

        // Below lower bound
        BEAST_EXPECT(!testUnknown("299"));

        // In bounds
        BEAST_EXPECT(testUnknown("300") == std::chrono::seconds{300});
        BEAST_EXPECT(testUnknown("301") == std::chrono::seconds{301});
        BEAST_EXPECT(testUnknown("1799") == std::chrono::seconds{1799});
        BEAST_EXPECT(testUnknown("1800") == std::chrono::seconds{1800});

        // Above upper bound
        BEAST_EXPECT(!testUnknown("1801"));

        testcase("overlay: diverged time");

        auto const testDiverged = [](std::string value) -> std::optional<std::chrono::seconds> {
            try
            {
                Config c;
                c.loadFromString("[overlay]\nmax_diverged_time=" + value);
                return c.maxDivergedTime;
            }
            catch (std::runtime_error const&)
            {
                return {};
            }
        };

        // Failures
        BEAST_EXPECT(!testDiverged("none"));
        BEAST_EXPECT(!testDiverged("0.5"));
        BEAST_EXPECT(!testDiverged("180 seconds"));
        BEAST_EXPECT(!testDiverged("9 minutes"));

        // Below lower bound
        BEAST_EXPECT(!testDiverged("0"));
        BEAST_EXPECT(!testDiverged("59"));

        // In bounds
        BEAST_EXPECT(testDiverged("60") == std::chrono::seconds{60});
        BEAST_EXPECT(testDiverged("61") == std::chrono::seconds{61});
        BEAST_EXPECT(testDiverged("899") == std::chrono::seconds{899});
        BEAST_EXPECT(testDiverged("900") == std::chrono::seconds{900});

        // Above upper bound
        BEAST_EXPECT(!testDiverged("901"));

        testcase("overlay: manifest counts");

        // Both keys share one range and one parse path, so exercise each
        // through the same helper.
        auto const testCount = [](std::string const& key,
                                  std::string const& value) -> std::optional<std::size_t> {
            try
            {
                Config c;
                c.loadFromString("[overlay]\n" + key + "=" + value);
                return key == "max_trusted_count" ? c.maxTrustedCount : c.maxUntrustedCount;
            }
            catch (std::runtime_error const&)
            {
                return {};
            }
        };

        for (auto const* key : {"max_untrusted_count", "max_trusted_count"})
        {
            // Failures. A bad value must surface as std::runtime_error, not
            // the std::bad_cast that the underlying parse throws.
            BEAST_EXPECT(!testCount(key, "none"));
            BEAST_EXPECT(!testCount(key, "0.5"));
            BEAST_EXPECT(!testCount(key, "400 manifests"));
            BEAST_EXPECT(!testCount(key, "-1"));

            // Below lower bound
            BEAST_EXPECT(!testCount(key, "0"));
            BEAST_EXPECT(!testCount(key, "49"));

            // In bounds
            BEAST_EXPECT(testCount(key, "50") == 50);
            BEAST_EXPECT(testCount(key, "51") == 51);
            BEAST_EXPECT(testCount(key, "300") == 300);
            BEAST_EXPECT(testCount(key, "400") == 400);
            BEAST_EXPECT(testCount(key, "999") == 999);
            BEAST_EXPECT(testCount(key, "1000") == 1000);

            // Above upper bound
            BEAST_EXPECT(!testCount(key, "1001"));
        }

        // Each key is independent: setting one leaves the other unset.
        {
            Config c;
            c.loadFromString("[overlay]\nmax_untrusted_count=500");
            BEAST_EXPECT(c.maxUntrustedCount == 500);
            BEAST_EXPECT(!c.maxTrustedCount);
        }
        {
            Config c;
            c.loadFromString("[overlay]\nmax_trusted_count=500");
            BEAST_EXPECT(c.maxTrustedCount == 500);
            BEAST_EXPECT(!c.maxUntrustedCount);
        }

        // Both can be set together.
        {
            Config c;
            c.loadFromString("[overlay]\nmax_untrusted_count=250\nmax_trusted_count=750");
            BEAST_EXPECT(c.maxUntrustedCount == 250);
            BEAST_EXPECT(c.maxTrustedCount == 750);
        }

        // Unset leaves no override, so the use sites fall back to the defaults.
        {
            Config c;
            c.loadFromString("[overlay]\nip_limit=64");
            BEAST_EXPECT(!c.maxUntrustedCount);
            BEAST_EXPECT(!c.maxTrustedCount);
        }

        // No [overlay] section at all leaves both unset too.
        {
            Config c;
            c.loadFromString("");
            BEAST_EXPECT(!c.maxUntrustedCount);
            BEAST_EXPECT(!c.maxTrustedCount);
        }
    }

    void
    testSectionParsing()
    {
        testcase("section parsing");

        auto const load = [](Config& c, std::string const& toLoad) {
            try
            {
                c.loadFromString(toLoad);
            }
            catch (std::runtime_error const& e)
            {
                return std::string(e.what());
            }
            return std::string();
        };

        // [relay_validations] and [relay_proposals] map a policy name to 1, 0
        // or -1.
        {
            Config c;
            BEAST_EXPECT(load(c, "[relay_validations]\nALL\n[relay_proposals]\ntrusted\n").empty());
            BEAST_EXPECT(c.relayUntrustedValidations == 1);
            BEAST_EXPECT(c.relayUntrustedProposals == 0);
        }
        {
            Config c;
            BEAST_EXPECT(
                load(c, "[relay_validations]\ntrusted\n[relay_proposals]\ndrop_untrusted\n")
                    .empty());
            BEAST_EXPECT(c.relayUntrustedValidations == 0);
            BEAST_EXPECT(c.relayUntrustedProposals == -1);
        }
        {
            Config c;
            BEAST_EXPECT(
                load(c, "[relay_validations]\nnone\n") ==
                "Invalid value specified in [relay_validations] section");
        }
        {
            Config c;
            BEAST_EXPECT(
                load(c, "[relay_proposals]\nnone\n") ==
                "Invalid value specified in [relay_proposals] section");
        }

        // Thread counts must be between 1 and 1024 inclusive.
        for (auto const* name : {"workers", "io_workers", "prefetch_workers"})
        {
            Config c;
            BEAST_EXPECT(load(c, std::format("[{}]\n1024\n", name)).empty());
            BEAST_EXPECT(
                load(c, std::format("[{}]\n0\n", name)) ==
                std::format("Invalid {}: must be between 1 and 1024 inclusive.", name));
            BEAST_EXPECT(
                load(c, std::format("[{}]\n1025\n", name)) ==
                std::format("Invalid {}: must be between 1 and 1024 inclusive.", name));
        }
        {
            Config c;
            BEAST_EXPECT(
                load(c, "[workers]\n8\n[io_workers]\n9\n[prefetch_workers]\n10\n").empty());
            BEAST_EXPECT(c.workers == 8);
            BEAST_EXPECT(c.ioWorkers == 9);
            BEAST_EXPECT(c.prefetchWorkers == 10);
        }

        // [reduce_relay] accepts the deprecated vp_enable in place of
        // vp_base_squelch_enable, but not both.
        {
            Config c;
            BEAST_EXPECT(load(c, "[reduce_relay]\nvp_enable=1\n").empty());
            BEAST_EXPECT(c.vpReduceRelayBaseSquelchEnable);
        }
        {
            Config c;
            BEAST_EXPECT(load(c, "[reduce_relay]\nvp_base_squelch_enable=1\n").empty());
            BEAST_EXPECT(c.vpReduceRelayBaseSquelchEnable);
        }
        {
            Config c;
            BEAST_EXPECT(
                !load(c, "[reduce_relay]\nvp_base_squelch_enable=0\nvp_enable=1\n").empty());
            BEAST_EXPECT(!c.vpReduceRelayBaseSquelchEnable);
        }
        {
            Config c;
            BEAST_EXPECT(load(c, "[reduce_relay]\n").empty());
            BEAST_EXPECT(!c.vpReduceRelayBaseSquelchEnable);
        }
    }

    void
    testToFees()
    {
        testcase("toFees");

        FeeSetup setup;

        setup.referenceFee = XRPAmount{17};
        setup.accountReserve = XRPAmount{3'000'017};
        setup.ownerReserve = XRPAmount{700'017};
        setup.gasLimit = 123'457;
        setup.bytecodeSizeLimit = 23'457;
        setup.gasPrice = 7'654'321;

        auto const fees = setup.toFees();

        BEAST_EXPECT(fees.base == setup.referenceFee);
        BEAST_EXPECT(fees.reserve == setup.accountReserve);
        BEAST_EXPECT(fees.increment == setup.ownerReserve);
        BEAST_EXPECT(fees.gasLimit == setup.gasLimit);
        BEAST_EXPECT(fees.bytecodeSizeLimit == setup.bytecodeSizeLimit);
        BEAST_EXPECT(fees.gasPrice == setup.gasPrice);
    }

    void
    testInvalidValue()
    {
        testcase("invalid value names the section");

        constexpr std::uint64_t kMaxDrops = std::numeric_limits<XRPAmount::value_type>::max();
        constexpr std::uint64_t kWrappedInterval = (std::uint64_t{1} << 32) + 60;

        // A value that does not parse throws std::runtime_error, which names
        // the section and the text.
        auto const load = [this](std::string const& section, std::string const& value) {
            std::string error;
            try
            {
                Config c;
                c.loadFromString(std::format("[{}]\n{}\n", section, value));
                fail(std::format("no exception for [{}] {}", section, value));
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            BEAST_EXPECT(
                error == std::format("Invalid value '{}' in [{}] section", value, section));
        };

        // One site of each shape: a typed read, a typed read followed by a
        // range check, a read whose named values come first, and a read
        // whose target type differs from the member. The last three rows
        // are a negative fee, one more than the largest count of drops that
        // an XRPAmount holds, and a sweep interval whose low 32 bits are a
        // valid interval.
        struct InvalidCase
        {
            std::string section;
            std::string value;
        };
        auto const cases = std::to_array<InvalidCase>({
            {.section = Sections::kPeerPrivate, .value = "maybe"},
            {.section = Sections::kWorkers, .value = "many"},
            {.section = Sections::kNetworkId, .value = "abc!"},
            {.section = Sections::kFeeDefault, .value = "ten"},
            {.section = Sections::kFeeDefault, .value = "-1"},
            {.section = Sections::kFeeDefault, .value = std::to_string(kMaxDrops + 1)},
            {.section = Sections::kSweepInterval, .value = std::to_string(kWrappedInterval)},
        });
        for (auto const& [section, value] : cases)
            load(section, value);
    }

    void
    testValidValue()
    {
        testcase("valid value is parsed");

        // Each load below sets one section, then checks the member it fills
        // and the clamp or bound applied to it.
        auto const load = [](std::string const& text) {
            Config c;
            c.loadFromString(text);
            return c;
        };
        auto const single = [&load](std::string const& section, std::string const& value) {
            return load(std::format("[{}]\n{}\n", section, value));
        };

        // The peer limits are read only when [peers_max] is absent, and each
        // one requires the other.
        {
            auto const c = load(
                std::format(
                    "[{}]\n200\n[{}]\n20\n", Sections::kPeersInMax, Sections::kPeersOutMax));
            BEAST_EXPECT(c.peersInMax == 200);
            BEAST_EXPECT(c.peersOutMax == 20);
        }

        // An absent section keeps the default of its member.
        BEAST_EXPECT(load("").sslVerify == Config{}.sslVerify);

        // Each of these sections fills one bool member, which is off by
        // default.
        struct BoolCase
        {
            std::string section;
            bool Config::* member;
        };
        auto const boolCases = std::to_array<BoolCase>({
            {.section = Sections::kPeerPrivate, .member = &Config::peerPrivate},
            {.section = Sections::kElbSupport, .member = &Config::elbSupport},
            {.section = Sections::kCompression, .member = &Config::compression},
            {.section = Sections::kLedgerReplay, .member = &Config::ledgerReplay},
            {.section = Sections::kBetaRpcApi, .member = &Config::betaRpcApi},
        });
        for (auto const& [section, member] : boolCases)
            BEAST_EXPECTS(single(section, "1").*member, section);

        // Each of these sections fills one int member, and no default is 7.
        struct IntCase
        {
            std::string section;
            int Config::* member;
        };
        auto const intCases = std::to_array<IntCase>({
            {.section = Sections::kPathSearchOld, .member = &Config::pathSearchOld},
            {.section = Sections::kPathSearch, .member = &Config::pathSearch},
            {.section = Sections::kPathSearchFast, .member = &Config::pathSearchFast},
            {.section = Sections::kPathSearchMax, .member = &Config::pathSearchMax},
            {.section = Sections::kWorkers, .member = &Config::workers},
            {.section = Sections::kIoWorkers, .member = &Config::ioWorkers},
            {.section = Sections::kPrefetchWorkers, .member = &Config::prefetchWorkers},
        });
        for (auto const& [section, member] : intCases)
            BEAST_EXPECTS(single(section, "7").*member == 7, section);

        BEAST_EXPECT(single(Sections::kPeersMax, "30").peersMax == 30);
        BEAST_EXPECT(single(Sections::kSigningSupport, "1").canSign());
        BEAST_EXPECT(!single(Sections::kSslVerify, "0").sslVerify);
        BEAST_EXPECT(single(Sections::kNetworkQuorum, "5").networkQuorum == 5);

        // The largest count of drops that an XRPAmount holds is accepted.
        constexpr auto kMaxDrops = std::numeric_limits<XRPAmount::value_type>::max();
        BEAST_EXPECT(
            single(Sections::kFeeDefault, std::to_string(kMaxDrops)).fees.referenceFee ==
            XRPAmount{kMaxDrops});

        BEAST_EXPECT(single(Sections::kNodeSize, "3").nodeSize == 3);
        BEAST_EXPECT(single(Sections::kNodeSize, "9").nodeSize == kMaxNodeSize);
        BEAST_EXPECT(
            single(Sections::kMaxSubscriptionsPerConnection, "500").maxSubscriptionsPerConnection ==
            500);
        BEAST_EXPECT(single(Sections::kLedgerHistory, "5000").ledgerHistory == 5000);
        BEAST_EXPECT(single(Sections::kFetchDepth, "500").fetchDepth == 500);
        BEAST_EXPECT(single(Sections::kFetchDepth, "5").fetchDepth == 10);
        BEAST_EXPECT(single(Sections::kSweepInterval, "60").sweepInterval == 60);
        BEAST_EXPECT(single(Sections::kMaxTransactions, "500").maxTransactions == 500);
        BEAST_EXPECT(
            single(Sections::kMaxTransactions, "50").maxTransactions == Config::kMinJobQueueTx);
        BEAST_EXPECT(
            single(Sections::kMaxTransactions, "5000").maxTransactions == Config::kMaxJobQueueTx);
    }

    void
    run() override
    {
        testLegacy();
        testConfigFile();
        testDbPath();
        testValidatorKeys();
        testValidatorsFile();
        testSetup(false);
        testSetup(true);
        testPort();
        testZeroPort();
        testWhitespace();
        testColons();
        testComments();
        testGetters();
        testAmendment();
        testOverlay();
        testNetworkID();
        testSingleSection();
        testSectionParsing();
        testDisabledPublicRpcs();
        testToFees();
        testInvalidValue();
        testValidValue();
    }
};

BEAST_DEFINE_TESTSUITE(Config, core, xrpl);

}  // namespace xrpl
