#pragma once

#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>

#include <filesystem>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl::tools {

/**
 * The command-line options. Each command reads only some of them; an unset
 * optional is an option not given.
 */
struct ToolOptions
{
    std::filesystem::path keyFile;  ///< The master key file.
    /**
     * Key type of a token's signing key. xrpld loads only secp256k1
     * validator tokens; ed25519 is for a publisher's signing key. Unset is
     * secp256k1.
     */
    std::optional<KeyType> tokenKeyType;
    std::optional<PublicKey> signingKey;             ///< External signing key a token delegates to.
    std::optional<std::filesystem::path> tokenFile;  ///< File holding a [validator_token] block.
    std::optional<std::filesystem::path> manifestFile;  ///< File holding a base64 manifest.
    /**
     * File to write a token, a manifest, a revocation or a signed list to
     * instead of stdout. A signed list is readable by everyone, the rest by
     * the owner only.
     */
    std::optional<std::filesystem::path> outFile;
    std::optional<unsigned> listVersion;  ///< Version of the signed list document. Unset is 1.
    std::optional<std::filesystem::path> appendFile;  ///< Version 2 list to add a blob to.
    /**
     * Unsigned list whose validators a published list must carry.
     */
    std::optional<std::filesystem::path> validatorsFile;
    std::optional<PublicKey> expectedKey;  ///< Master key a published list must be signed under.
};

/**
 * A command line the tool refuses before it runs a command: an unknown
 * command, a wrong number of arguments, or an option the command does not
 * take or cannot parse. The process exits with 2 for it.
 */
class UsageError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

/**
 * Whether @p command takes the option whose long name is @p option.
 *
 * @param command The command name
 * @param option The option's long name, without `--`
 * @return Whether the command takes the option
 *
 * @throws UsageError if the command is unknown
 */
[[nodiscard]] bool
takesOption(std::string_view command, std::string_view option);

/**
 * Writes every command with its arguments and its help.
 *
 * @param out The stream to write to
 */
void
printCommands(std::ostream& out);

/**
 * Parses a public key given as base58 (`nHB...`), hex or base64: the
 * encodings `create_external`, `--signing-key` and `--expected-key` take.
 *
 * @param data The encoded key
 * @return The public key
 *
 * @throws std::runtime_error if none of the encodings yields a public key
 */
[[nodiscard]] PublicKey
parsePublicKey(std::string const& data);

/**
 * The key file used when `--keyfile` is not given:
 * `<home>/.xrpld/validator-keys.json`, or the legacy
 * `<home>/.ripple/validator-keys.json` when only that one exists, the same
 * order xrpld reads its config file under its current and legacy names.
 *
 * @param home The user's home directory
 * @return The key file's path
 */
[[nodiscard]] std::filesystem::path
defaultKeyFile(std::filesystem::path const& home);

/**
 * Reads a key file.
 *
 * @param keyFile The key file's path
 * @return The keys it holds
 *
 * @throws std::runtime_error if the file cannot be read, is not a JSON
 *         object, or `SigningKeys::fromJson` refuses it
 */
[[nodiscard]] SigningKeys
loadKeyFile(std::filesystem::path const& keyFile);

/**
 * Replaces a key file whole, readable by its owner only, creating its
 * directory when missing. A failed write leaves the previous file.
 *
 * @param keyFile The key file's path
 * @param keys The keys to write
 *
 * @throws std::runtime_error if the file cannot be written or is a symlink
 */
void
saveKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys);

/**
 * Creates a key file readable by its owner only, creating its directory when
 * missing.
 *
 * @param keyFile The key file's path
 * @param keys The keys to write
 *
 * @throws std::runtime_error if the file exists or cannot be written
 */
void
createKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys);

/**
 * Runs one command. Results go to @p out, warnings and notes to @p err.
 * The caller refuses an option the command does not take (`takesOption`).
 *
 * @param command The command name
 * @param args The command's arguments
 * @param options The parsed options
 * @param out The stream for results
 * @param err The stream for warnings and notes
 * @return The process exit code
 *
 * @throws UsageError for an unknown command or a wrong number of arguments
 * @throws std::runtime_error naming what else went wrong. Nothing has been
 *         written to a key file or an output file when it throws before
 *         that write. A failed write to @p out is thrown after the key
 *         file was updated: the undelivered token is not recoverable and
 *         the next token takes the next sequence.
 */
int
runCommand(
    std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::ostream& out,
    std::ostream& err);

}  // namespace xrpl::tools
