#include <tools/validator-keys/Commands.h>

#include <xrpl/basics/contract.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>

#include <boost/program_options.hpp>

#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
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

PublicKey
publicKeyOption(boost::program_options::variables_map const& vm, char const* name)
{
    try
    {
        return parsePublicKey(vm[name].as<std::string>());
    }
    catch (std::runtime_error const& e)
    {
        Throw<UsageError>(e.what());
    }
}

// The options of a command line whose option names the command takes.
ToolOptions
toolOptions(boost::program_options::variables_map const& vm, std::string const& command)
{
    ToolOptions options;
    if (takesOption(command, "keyfile"))
    {
        if (vm.contains("keyfile"))
        {
            options.keyFile = vm["keyfile"].as<std::string>();
        }
        else
        {
            auto const* home = std::getenv("HOME");
            if (home == nullptr || *home == '\0')
                Throw<UsageError>("HOME is not set; give --keyfile");
            options.keyFile = defaultKeyFile(home);
        }
    }
    if (vm.contains("token-key-type"))
    {
        auto const name = vm["token-key-type"].as<std::string>();
        options.tokenKeyType = keyTypeFromString(name);
        if (!options.tokenKeyType)
            Throw<UsageError>("Unknown key type: " + name);
    }
    if (vm.contains("signing-key"))
        options.signingKey = publicKeyOption(vm, "signing-key");
    if (vm.contains("token-file"))
        options.tokenFile = vm["token-file"].as<std::string>();
    if (vm.contains("manifest-file"))
        options.manifestFile = vm["manifest-file"].as<std::string>();
    if (vm.contains("out"))
        options.outFile = vm["out"].as<std::string>();
    if (vm.contains("list-version"))
        options.listVersion = vm["list-version"].as<unsigned>();
    if (vm.contains("append"))
        options.appendFile = vm["append"].as<std::string>();
    if (vm.contains("validators"))
        options.validatorsFile = vm["validators"].as<std::string>();
    if (vm.contains("expected-key"))
        options.expectedKey = publicKeyOption(vm, "expected-key");
    return options;
}

}  // namespace
}  // namespace xrpl::tools

int
main(int argc, char* const* argv)
{
    namespace po = boost::program_options;
    using namespace xrpl::tools;

    po::options_description general("Options");
    general.add_options()("help,h", "Display this message.")(
        "version", "Display the build version.")(
        "keyfile",
        po::value<std::string>(),
        "Specify the key file (default: ~/.xrpld/validator-keys.json, or "
        "~/.ripple/validator-keys.json when only that one exists).")(
        "token-key-type",
        po::value<std::string>(),
        "Key type of a token's signing key: secp256k1 (default; the only type xrpld loads "
        "from [validator_token]) or ed25519 (for a publisher's signing key).")(
        "signing-key",
        po::value<std::string>(),
        "External signing key a token delegates to, as base58, hex or base64 (start_token).")(
        "token-file", po::value<std::string>(), "File holding a [validator_token] block.")(
        "manifest-file", po::value<std::string>(), "File holding a base64 manifest.")(
        "out",
        po::value<std::string>(),
        "Write the token, manifest, revocation or signed list to this file; a signed list "
        "is readable by everyone, the rest by the owner only.")(
        "list-version", po::value<unsigned>(), "Signed list version: 1 (default) or 2.")(
        "append", po::value<std::string>(), "Version 2 list to add the new blob to.")(
        "validators",
        po::value<std::string>(),
        "Unsigned list whose validators a published list must carry (verify_list).")(
        "expected-key",
        po::value<std::string>(),
        "Master key a published list must be signed under (verify_list).");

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
        po::notify(vm);
    }
    catch (std::exception const& e)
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
        auto const args = vm.contains("arguments") ? vm["arguments"].as<std::vector<std::string>>()
                                                   : std::vector<std::string>();
        return runCommand(command, args, toolOptions(vm, command), std::cout, std::cerr);
    }
    catch (UsageError const& e)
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
