#include <tools/validator-keys/Commands.h>
#include <tools/validator-keys/Error.h>
#include <tools/validator-keys/Files.h>
#include <tools/validator-keys/ListSigning.h>

#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>

#include <boost/program_options.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <expected>
#include <format>
#include <iostream>
#include <limits>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::tools {
namespace {

/**
 * The exit code of a command line the tool refuses.
 */
constexpr int kUsageExit = 2;

void
printHelp(std::ostream& out, boost::program_options::options_description const& description)
{
    out << "validator-keys [options] <command> [<argument> ...]\n"
        << description << "\nCommands:\n";
    printCommands(out);
}

/**
 * The options, each declared with the field of the options it sets. The fields
 * are set by po::notify, after the command is known to take every option
 * given.
 *
 * The option parser calls each notifier, so a notifier has no caller to
 * return an error to: one that refuses a value writes the message to
 * `refused` unless an earlier one did. Both arguments must outlive the
 * call of po::notify.
 */
[[nodiscard]] boost::program_options::options_description
optionsDescription(ToolOptions& options, std::optional<std::string>& refused)
{
    namespace po = boost::program_options;
    auto const sets = [](auto& field) {
        return po::value<std::string>()->notifier(
            [&field](std::string const& value) { field = value; });
    };
    // Keeps the first refusal. The notifiers hold a copy: they run after this
    // function returns.
    auto const refuse = [&refused](std::string message) {
        if (!refused)
            refused = std::move(message);
    };
    auto const setsKey = [refuse](std::optional<PublicKey>& field) {
        return po::value<std::string>()->notifier([&field, refuse](std::string const& value) {
            if (auto const key = parsePublicKey(value))
            {
                field = *key;
            }
            else
            {
                refuse(key.error().message);
            }
        });
    };

    po::options_description general("Options");
    general.add_options()("help,h", "Display this message.")(
        "version", "Display the build version.")(
        "keyfile",
        sets(options.keyFile),
        "Specify the key file (default: ~/.xrpld/validator-keys.json, or "
        "~/.ripple/validator-keys.json when only that one exists).")(
        "token-sequence",
        po::value<std::uint32_t>()->notifier([&options, refuse](std::uint32_t sequence) {
            // One token must still fit below the revocation sequence.
            if (sequence <= std::numeric_limits<std::uint32_t>::max() - 2)
            {
                options.tokenSequence = sequence;
            }
            else
            {
                refuse(
                    std::format("The token sequence is too high for another token: {}", sequence));
            }
        }),
        "Sequence of the manifest in use for a master key made elsewhere; the first token "
        "follows it (create_keys, create_external).")(
        "key-type",
        po::value<std::string>()->notifier([&options, refuse](std::string const& name) {
            options.keyType = keyTypeFromString(name);
            if (!options.keyType)
                refuse(std::format("Unknown key type: {}", name));
        }),
        "Key type of a new master key: ed25519 (default) or secp256k1 (create_keys).")(
        "token-key-type",
        po::value<std::string>()->notifier([&options, refuse](std::string const& name) {
            options.tokenKeyType = keyTypeFromString(name);
            if (!options.tokenKeyType)
                refuse(std::format("Unknown key type: {}", name));
        }),
        "Key type of a token's signing key: secp256k1 (default; the only type xrpld loads "
        "from [validator_token]) or ed25519 (for a publisher's signing key).")(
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
        po::value<unsigned>()->notifier([&options, refuse](unsigned version) {
            if (version == kListVersion1 || version == kListVersion2)
            {
                options.listVersion = version;
            }
            else
            {
                refuse(std::format("Unknown list version: {}", version));
            }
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

/**
 * Runs the command the parsed command line names: refuses an option the
 * command does not take, sets the options, and gives the key file its default.
 * A value that a notifier refused is in `refused` after po::notify.
 */
[[nodiscard]] Expected<int>
runTool(
    boost::program_options::variables_map& variables,
    ToolOptions& options,
    std::optional<std::string> const& refused)
{
    auto const command = variables["command"].as<std::string>();
    auto const taken = commandOptions(command);
    if (!taken)
        return std::unexpected(taken.error());
    for (auto const& [name, value] : variables)
    {
        if (name != "command" && name != "arguments" &&
            !std::ranges::contains(*taken, std::string_view(name)))
        {
            return usageError(
                std::format("Syntax error: --{} does not apply to {}", name, command));
        }
    }
    boost::program_options::notify(variables);
    if (refused)
        return usageError(*refused);
    bool const takesKeyFile = std::ranges::contains(*taken, std::string_view("keyfile"));
    bool const keyFileGiven = variables.contains("keyfile");
    if (takesKeyFile && !keyFileGiven)
    {
        auto const* home = std::getenv("HOME");
        if (home == nullptr || *home == '\0')
            return usageError("HOME is not set; give --keyfile");
        options.keyFile = defaultKeyFile(home);
    }
    std::vector<std::string> args;
    if (variables.contains("arguments"))
        args = variables["arguments"].as<std::vector<std::string>>();
    return runCommand(command, args, options, std::cin, std::cout, std::cerr);
}

}  // namespace
}  // namespace xrpl::tools

int
main(int argc, char* const* argv)
{
    namespace po = boost::program_options;
    using namespace xrpl::tools;

    ToolOptions options;
    std::optional<std::string> refused;
    auto const general = optionsDescription(options, refused);

    po::options_description hidden;
    hidden.add_options()("command", po::value<std::string>())(
        "arguments", po::value<std::vector<std::string>>());
    po::positional_options_description positional;
    positional.add("command", 1).add("arguments", -1);

    po::options_description all;
    all.add(general).add(hidden);

    po::variables_map variables;
    try
    {
        po::store(
            po::command_line_parser(argc, argv).options(all).positional(positional).run(),
            variables);
    }
    // The option parser throws only types that derive from std::exception.
    catch (std::exception const& error)  // LCOV_EXCL_BR_LINE
    {
        std::cerr << std::format(
            "validator-keys: {}\nUse '--help' for a list of options.\n", error.what());
        return kUsageExit;
    }

    if (variables.contains("version"))
    {
        std::cout << std::format(
            "validator-keys version {}\n", xrpl::build_info::getVersionString());
        return EXIT_SUCCESS;
    }
    if (variables.contains("help"))
    {
        printHelp(std::cout, general);
        return EXIT_SUCCESS;
    }
    if (!variables.contains("command"))
    {
        printHelp(std::cerr, general);
        return kUsageExit;
    }

    try
    {
        auto const exitCode = runTool(variables, options, refused);
        if (!exitCode)
        {
            std::cerr << exitCode.error().message << "\n";
            return exitCode.error().kind == Error::Kind::Usage ? kUsageExit : EXIT_FAILURE;
        }
        return *exitCode;
    }
    // The tool returns its own errors as values. What is caught here is thrown
    // by a library the tool calls, and each such type derives from
    // std::exception.
    catch (std::exception const& error)  // LCOV_EXCL_BR_LINE
    {
        std::cerr << error.what() << "\n";
        return EXIT_FAILURE;
    }
}
