#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/KeyType.h>

#include <boost/program_options.hpp>

#include <tools/validator-keys/Commands.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// LCOV_EXCL_START
namespace {

std::string
getEnvVar(char const* name)
{
    auto const v = std::getenv(name);
    return v == nullptr ? std::string() : std::string(v);
}

void
printHelp(boost::program_options::options_description const& desc)
{
    std::cerr << "validator-keys [options] <command> [<argument> ...]\n"
              << desc << std::endl
              << "Commands: \n"
                 "     create_keys                   Generate validator keys; --key-type "
                 "sets the master key type.\n"
                 "     create_token                  Generate validator token.\n"
                 "     revoke_keys                   Revoke validator keys.\n"
                 "     sign <data>                   Sign string with validator "
                 "key.\n"
                 "     sign_hex <data>               Decode and sign hex string with "
                 "validator key.\n"
                 "     show_manifest [hex|base64]    Displays the last generated "
                 "manifest\n"
                 "     set_domain <domain>           Associate a domain with the "
                 "validator key.\n"
                 "     clear_domain                  Disassociate a domain from a "
                 "validator key.\n"
                 "     attest_domain                 Produce the attestation string "
                 "for a domain.\n"
                 "Commands for signing externally: \n"
                 "     create_external <public key>  Generate validator keys without "
                 "a secret.\n"
                 "     start_token                   Print the bytes a token's "
                 "signatures cover; --signing-key delegates to an external key.\n"
                 "     finish_token <master sig> [<signing sig>]\n"
                 "                                   Finish the token with the "
                 "external signature(s).\n"
                 "     start_revoke_keys             Print the bytes a revocation's "
                 "signature covers.\n"
                 "     finish_revoke_keys <sig>      Finish the revocation with the "
                 "external signature.\n"
                 "Commands for validator lists: \n"
                 "     sign_list <unsigned list>     Sign a list with --token-file.\n"
                 "     start_sign_list <unsigned list>\n"
                 "                                   Print the bytes to sign with an "
                 "external signing key; needs --manifest-file.\n"
                 "     finish_sign_list <sig> <unsigned list>\n"
                 "                                   Assemble the signed list from an "
                 "external signature; needs --manifest-file.\n"
                 "     verify_list <list>            Check a published list; "
                 "--validators and --expected-key add checks.\n";
}

}  // namespace

int
main(int argc, char* const* argv)
{
    namespace po = boost::program_options;
    using namespace xrpl::tools;

    po::options_description general("General Options");
    general.add_options()("help,h", "Display this message.")(
        "keyfile",
        po::value<std::string>(),
        "Specify the key file (default: ~/.xrpld/validator-keys.json, or "
        "~/.ripple/validator-keys.json when only that one exists).")(
        "key-type",
        po::value<std::string>(),
        "Key type of the master key create_keys makes: ed25519 (default), secp256k1, "
        "dilithium (peers accept a dilithium key only once the Quantum amendment is enabled), "
        "uov (for a validator or a publisher; a server names it by its reference), falcon "
        "(peers accept a falcon key only once the QuantumFalcon amendment is enabled), "
        "shrincs (peers accept a shrincs key only once the QuantumShrincs amendment is "
        "enabled; its counter file goes in --shrincs-state) or sphincs (peers accept a "
        "sphincs key only once the QuantumSphincs amendment is enabled).")(
        "token-key-type",
        po::value<std::string>(),
        "Key type of a token's signing key: secp256k1 (default), dilithium (xrpld loads it "
        "with [validator_key_type] dilithium), uov (xrpld loads it with "
        "[validator_ephemeral_key_type] uov; the default and the only type under a uov master "
        "key), falcon (xrpld loads it with [validator_key_type] falcon; the default under a "
        "falcon master key), shrincs (xrpld loads it with [validator_key_type] shrincs; the "
        "default under a shrincs master key), sphincs (xrpld loads it with "
        "[validator_key_type] sphincs; the default under a sphincs master key) or ed25519 (for "
        "a publisher's signing key).")(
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
        "Master key a published list must be signed under (verify_list).")(
        "shrincs-state",
        po::value<std::string>(),
        "Directory of the counters of SHRINCS master keys (default: "
        "~/.xrplf-alphanet/shrincs-state). Never back it up or restore it.")(
        "version", "Display the build version.");

    po::options_description hidden("Hidden options");
    hidden.add_options()("command", po::value<std::string>(), "Command.")(
        "arguments",
        po::value<std::vector<std::string>>()->default_value(std::vector<std::string>(), "empty"),
        "Arguments.");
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
    catch (std::exception const&)
    {
        std::cerr << "validator-keys: Incorrect command line syntax." << std::endl;
        std::cerr << "Use '--help' for a list of options." << std::endl;
        return EXIT_FAILURE;
    }

    if (vm.contains("version"))
    {
        std::cout << "validator-keys version " << xrpl::build_info::getVersionString() << std::endl;
        return EXIT_SUCCESS;
    }

    if (vm.contains("help") || !vm.contains("command"))
    {
        printHelp(general);
        return EXIT_SUCCESS;
    }

    try
    {
        std::string const homeDir = getEnvVar("HOME");
        ToolOptions options;
        options.keyFile = vm.contains("keyfile")
            ? std::filesystem::path(vm["keyfile"].as<std::string>())
            : defaultKeyFile(
                  homeDir.empty() ? std::filesystem::current_path()
                                  : std::filesystem::path(homeDir));

        if (vm.contains("key-type"))
        {
            auto const keyType = xrpl::keyTypeFromString(vm["key-type"].as<std::string>());
            if (!keyType)
                throw std::runtime_error("Unknown key type: " + vm["key-type"].as<std::string>());
            options.keyType = keyType;
        }
        if (vm.contains("token-key-type"))
        {
            auto const keyType = xrpl::keyTypeFromString(vm["token-key-type"].as<std::string>());
            if (!keyType)
            {
                throw std::runtime_error(
                    "Unknown key type: " + vm["token-key-type"].as<std::string>());
            }
            options.tokenKeyType = keyType;
        }
        if (vm.contains("signing-key"))
            options.signingKey = parsePublicKey(vm["signing-key"].as<std::string>());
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
            options.expectedKey = parsePublicKey(vm["expected-key"].as<std::string>());
        if (vm.contains("shrincs-state"))
            options.shrincsState = vm["shrincs-state"].as<std::string>();

        return runCommand(
            vm["command"].as<std::string>(),
            vm["arguments"].as<std::vector<std::string>>(),
            options,
            std::cout,
            std::cerr);
    }
    catch (std::exception const& e)
    {
        std::cerr << e.what() << "\n";
        return EXIT_FAILURE;
    }
}
// LCOV_EXCL_STOP
