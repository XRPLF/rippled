#pragma once

#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>

#include <cstdint>
#include <filesystem>
#include <istream>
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
    std::filesystem::path keyFile;   ///< The master key file.
    std::optional<KeyType> keyType;  ///< Key type of a new master key. Unset is ed25519.
    /**
     * Sequence of the manifest in use for a master key made elsewhere, so the
     * first token of a new key file follows it. Unset is 0.
     */
    std::optional<std::uint32_t> tokenSequence;
    /**
     * Key type of a token's signing key. xrpld loads a secp256k1 validator
     * token, a falcon one under [validator_key_type] falcon, or a sphincs one
     * under [validator_key_type] sphincs; ed25519 is for a publisher's signing
     * key. Unset is falcon under a falcon master key, sphincs under a sphincs
     * master key, and secp256k1 under another.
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
 * Runs one command. Results go to @p out, warnings and notes to @p err.
 * The caller refuses an option the command does not take (`takesOption`).
 *
 * @param command The command name
 * @param args The command's arguments
 * @param options The parsed options
 * @param in The stream a signature made outside the tool is read from, one
 *        line for each
 * @param out The stream for results, and for the bytes to sign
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
    std::istream& in,
    std::ostream& out,
    std::ostream& err);

}  // namespace xrpl::tools
