#pragma once

#include <tools/validator-keys/Error.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/json/json_value.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace xrpl::tools {

/**
 * The largest file the tool reads besides a key file, and the largest signed
 * list it writes: more than any list document needs.
 */
inline constexpr std::size_t kMaxFileBytes = 4 * 1024 * 1024;

/**
 * Reads a file of at most `kMaxFileBytes`.
 *
 * @param file The file's path
 * @return The file's contents, or an error if the file cannot be read or is
 *         larger
 */
[[nodiscard]] Expected<std::string>
readFile(std::filesystem::path const& file);

/**
 * Parses JSON text.
 *
 * @param text The text
 * @return The value, or nothing if @p text is not JSON
 */
[[nodiscard]] std::optional<json::Value>
parseJson(std::string const& text);

/**
 * Reads a token from a file holding the [validator_token] block as
 * `create_token` prints it.
 *
 * The section header and `#` comment lines are ignored and the base64 lines
 * are joined.
 *
 * @param tokenFile The token file's path
 * @return The token, or an error if the file cannot be read or is not a
 *         token
 */
[[nodiscard]] Expected<ValidatorToken>
loadTokenFile(std::filesystem::path const& tokenFile);

/**
 * Reads a base64 manifest from a file.
 *
 * Comment lines and line breaks are ignored.
 *
 * @param manifestFile The manifest file's path
 * @return The manifest, or an error if the file cannot be read or the
 *         manifest does not deserialize and verify
 */
[[nodiscard]] Expected<Manifest>
loadManifestFile(std::filesystem::path const& manifestFile);

/**
 * Who can read a file the tool writes.
 */
enum class FileMode {
    /**
     * Only its owner can read or write it: a key file, a token, a manifest, a
     * revocation.
     */
    OwnerOnly,
    Published,  ///< Readable by everyone: a signed list, which is meant to be served.
};

/**
 * A file written whole. The text goes to a temporary file beside the target,
 * readable by its owner only, and `commit` renames it over the target. The
 * destructor removes a temporary file that was not committed, so a failed
 * command leaves the target as it was.
 */
class TempFile
{
private:
    std::filesystem::path target_;
    std::string what_;
    std::string temp_;
    FileMode mode_;
    int fd_ = -1;
    bool committed_ = false;

public:
    /**
     * Removes the temporary file unless it was committed.
     */
    ~TempFile();

    TempFile(TempFile const&) = delete;
    TempFile&
    operator=(TempFile const&) = delete;

    /**
     * Takes over the temporary file of @p other, which then removes nothing.
     *
     * @param other The file to take over
     */
    TempFile(TempFile&& other) noexcept;
    TempFile&
    operator=(TempFile&&) = delete;

    /**
     * Creates the temporary file beside @p target.
     *
     * @param target The file to replace
     * @param what Names the file in errors: "key file", "output file"
     * @param mode Who can read the target after `commit`
     * @return The file, or an error if the target is a symlink or a
     *         directory, or the temporary file cannot be created
     */
    [[nodiscard]] static Expected<TempFile>
    create(std::filesystem::path target, std::string what, FileMode mode);

    /**
     * Appends @p text to the temporary file.
     *
     * @param text The text to write
     * @return Nothing, or an error if the write fails
     */
    [[nodiscard]] Expected<void>
    write(std::string_view text);

    /**
     * Syncs the temporary file and renames it over the target.
     *
     * @return Nothing, or an error if the sync or the rename fails
     */
    [[nodiscard]] Expected<void>
    commit();

    /**
     * Syncs the temporary file and gives it the target's name only if no
     * file, directory or symlink has that name.
     *
     * @return Nothing, or an error if the name is taken, the sync fails, or
     *         the filesystem cannot link the file (it has no hard links)
     */
    [[nodiscard]] Expected<void>
    commitNew();

    /**
     * Returns the file `commit` replaces.
     *
     * @return The target's path
     */
    [[nodiscard]] std::filesystem::path const&
    target() const
    {
        return target_;
    }

private:
    // Holds a temporary file that is open as `fd` under the name `temp`.
    TempFile(
        std::filesystem::path target,
        std::string what,
        std::string temp,
        FileMode mode,
        int fd);

    // Syncs and closes the temporary file, with the target's mode.
    [[nodiscard]] Expected<void>
    sync();
};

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
 * @return The keys it holds, or an error if the file cannot be read, is not
 *         a JSON object, or `SigningKeys::fromJson` refuses it
 */
[[nodiscard]] Expected<SigningKeys>
loadKeyFile(std::filesystem::path const& keyFile);

/**
 * Replaces a key file whole, readable by its owner only, creating its
 * directory when missing.
 *
 * A failed write leaves the previous file.
 *
 * @param keyFile The key file's path
 * @param keys The keys to write
 * @return Nothing, or an error if the file cannot be written or is a symlink
 */
[[nodiscard]] Expected<void>
saveKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys);

/**
 * Creates a key file readable by its owner only, creating its directory when
 * missing.
 *
 * @param keyFile The key file's path
 * @param keys The keys to write
 * @return Nothing, or an error if the file exists or cannot be written
 */
[[nodiscard]] Expected<void>
createKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys);

}  // namespace xrpl::tools
