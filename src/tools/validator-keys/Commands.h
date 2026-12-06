#pragma once

#include <tools/validator-keys/Error.h>

#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl::tools {

/**
 * The most base64 characters in one line of a config block the tool prints.
 */
inline constexpr std::size_t kBlockLineLength = 72;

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
 * Returns the options @p command takes.
 *
 * @param command The command name
 * @return The long names of the options, without `--`, or a usage error if
 *         the command is unknown. An entry that is empty names no option.
 */
[[nodiscard]] Expected<std::span<std::string_view const>>
commandOptions(std::string_view command);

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
 * @return The public key, or an error if none of the encodings yields a
 *         public key that `acceptedKey` accepts
 */
[[nodiscard]] Expected<PublicKey>
parsePublicKey(std::string const& data);

/**
 * Returns a time as seconds since the XRP Ledger epoch.
 *
 * @param now The time; the system clock's unless given
 * @return The seconds, or an error if the time is outside the range of
 *         network time
 */
[[nodiscard]] Expected<std::uint32_t>
netClockNow(std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

/**
 * A function that returns the time now.
 */
using Clock = std::chrono::system_clock::time_point (*)();

/**
 * Runs one command.
 *
 * Results go to @p out, warnings and notes to @p err. The caller refuses an option the command does
 * not take (`commandOptions`).
 *
 * @param command The command name
 * @param args The command's arguments
 * @param options The parsed options
 * @param in The stream a signature made outside the tool is read from, one
 *        line for each
 * @param out The stream for results, and for the bytes to sign
 * @param err The stream for warnings and notes
 * @param clock The clock a command reads the time from
 * @return The process exit code; or a usage error for an unknown command or
 *         a wrong number of arguments; or an error that names what else went
 *         wrong. Nothing has been written to a key file or an output file
 *         when the error comes before that write. A failed write to @p out
 *         is an error after the key file was updated: the undelivered token
 *         is not recoverable and the next token takes the next sequence.
 */
[[nodiscard]] Expected<int>
runCommand(
    std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::istream& in,
    std::ostream& out,
    std::ostream& err,
    Clock clock = [] { return std::chrono::system_clock::now(); });

}  // namespace xrpl::tools
