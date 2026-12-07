#include <tools/validator-keys/Commands.h>
#include <tools/validator-keys/Files.h>

#include <xrpl/basics/contract.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>

#include <boost/program_options.hpp>

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <limits>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace xrpl::tools {
namespace {

// The exit code of a command line the tool refuses.
constexpr int kUsageExit = 2;

void
printHelp(std::ostream& out, boost::program_options::options_description const& desc)
{
    out << "validator-keys [options] <command> [<argument> ...]\n" << desc << "\nCommands:\n";
    printCommands(out);
}

// A public key given as an option's value; one that does not parse is a
// usage error.
PublicKey
publicKeyOption(std::string const& value)
{
    try
    {
        return parsePublicKey(value);
    }
    // parsePublicKey throws only std::runtime_error.
    catch (std::runtime_error const& e)  // LCOV_EXCL_BR_LINE
    {
        Throw<UsageError>(e.what());
    }
}

// The options, each declared with the field of the options it sets. The fields
// are set by po::notify, after the command is known to take every option
// given.
boost::program_options::options_description
optionsDescription(ToolOptions& options)
{
    namespace po = boost::program_options;
    auto const sets = [](auto& field) {
        return po::value<std::string>()->notifier(
            [&field](std::string const& value) { field = value; });
    };
    auto const setsKey = [](std::optional<PublicKey>& field) {
        return po::value<std::string>()->notifier(
            [&field](std::string const& value) { field = publicKeyOption(value); });
    };

    po::options_description general("Options");
    general.add_options()("help,h", "Display this message.")(
        "version", "Display the build version.")(
        "keyfile",
        sets(options.keyFile),
        "Specify the key file (default: ~/.xrpld/validator-keys.json, or "
        "~/.ripple/validator-keys.json when only that one exists).")(
        "token-sequence",
        po::value<std::uint32_t>()->notifier([&options](std::uint32_t sequence) {
            // One token must still fit below the revocation sequence.
            if (sequence > std::numeric_limits<std::uint32_t>::max() - 2)
            {
                Throw<UsageError>(
                    "The token sequence is too high for another token: " +
                    std::to_string(sequence));
            }
            options.tokenSequence = sequence;
        }),
        "Sequence of the manifest in use for a master key made elsewhere; the first token "
        "follows it (create_keys, create_external).")(
        "key-type",
        po::value<std::string>()->notifier([&options](std::string const& name) {
            options.keyType = keyTypeFromString(name);
            if (!options.keyType)
                Throw<UsageError>("Unknown key type: " + name);
        }),
        "Key type of a new master key: ed25519 (default), secp256k1, falcon or sphincs "
        "(create_keys).")(
        "token-key-type",
        po::value<std::string>()->notifier([&options](std::string const& name) {
            options.tokenKeyType = keyTypeFromString(name);
            if (!options.tokenKeyType)
                Throw<UsageError>("Unknown key type: " + name);
        }),
        "Key type of a token's signing key: secp256k1 (the default under a secp256k1 or "
        "ed25519 master key), falcon (the default under a falcon master key; xrpld loads it "
        "with [validator_key_type] falcon), sphincs (the default under a sphincs master key; "
        "xrpld loads it with [validator_key_type] sphincs) or ed25519 (for a publisher's "
        "signing key).")(
        "signing-key",
        setsKey(options.signingKey),
        "External signing key a token delegates to, as base58, hex or base64 (create_token).")(
        "token-file", sets(options.tokenFile), "File holding a [validator_token] block.")(
        "manifest-file", sets(options.manifestFile), "File holding a base64 manifest.")(
        "out",
        sets(options.outFile),
        "Write the token, manifest, revocation or signed list to this file; a signed list "
        "is readable by everyone, the rest by the owner only.")(
        "list-version",
        po::value<unsigned>()->notifier([&options](unsigned version) {
            if (version != 1 && version != 2)
                Throw<UsageError>("Unknown list version: " + std::to_string(version));
            options.listVersion = version;
        }),
        "Signed list version: 1 (default) or 2.")(
        "append", sets(options.appendFile), "Version 2 list to add the new blob to.")(
        "validators",
        sets(options.validatorsFile),
        "Unsigned list whose validators a published list must carry (verify_list).")(
        "expected-key",
        setsKey(options.expectedKey),
        "Master key a published list must be signed under (verify_list).");
    return general;
}

}  // namespace
}  // namespace xrpl::tools

int
main(int argc, char* const* argv)
{
    namespace po = boost::program_options;
    using namespace xrpl::tools;

    ToolOptions options;
    auto const general = optionsDescription(options);

    po::options_description hidden;
    hidden.add_options()("command", po::value<std::string>())(
        "arguments", po::value<std::vector<std::string>>());
    po::positional_options_description positional;
    positional.add("command", 1).add("arguments", -1);

    po::options_description all;
    all.add(general).add(hidden);

    po::variables_map vm;
    try
    {
        po::store(
            po::command_line_parser(argc, argv).options(all).positional(positional).run(), vm);
    }
    // The option parser throws only types that derive from std::exception.
    catch (std::exception const& e)  // LCOV_EXCL_BR_LINE
    {
        std::cerr << "validator-keys: " << e.what() << "\nUse '--help' for a list of options.\n";
        return kUsageExit;
    }

    if (vm.contains("version"))
    {
        std::cout << "validator-keys version " << xrpl::build_info::getVersionString() << "\n";
        return EXIT_SUCCESS;
    }
    if (vm.contains("help"))
    {
        printHelp(std::cout, general);
        return EXIT_SUCCESS;
    }
    if (!vm.contains("command"))
    {
        printHelp(std::cerr, general);
        return kUsageExit;
    }

    try
    {
        auto const command = vm["command"].as<std::string>();
        for (auto const& [name, value] : vm)
        {
            if (name != "command" && name != "arguments" && !takesOption(command, name))
            {
                xrpl::Throw<UsageError>(
                    std::format("Syntax error: --{} does not apply to {}", name, command));
            }
        }
        po::notify(vm);
        bool const takesKeyFile = takesOption(command, "keyfile");
        bool const keyFileGiven = vm.contains("keyfile");
        if (takesKeyFile && !keyFileGiven)
        {
            auto const* home = std::getenv("HOME");
            if (home == nullptr || *home == '\0')
                xrpl::Throw<UsageError>("HOME is not set; give --keyfile");
            options.keyFile = defaultKeyFile(home);
        }
        std::vector<std::string> args;
        if (vm.contains("arguments"))
            args = vm["arguments"].as<std::vector<std::string>>();
        return runCommand(command, args, options, std::cin, std::cout, std::cerr);
    }
    // Every error the tool throws derives from std::exception, so the edge
    // for a type neither clause takes is not judged.
    catch (UsageError const& e)  // LCOV_EXCL_BR_LINE
    {
        std::cerr << e.what() << "\n";
        return kUsageExit;
    }
    catch (std::exception const& e)
    {
        std::cerr << e.what() << "\n";
        return EXIT_FAILURE;
    }
}
