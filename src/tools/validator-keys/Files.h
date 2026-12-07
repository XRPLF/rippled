#pragma once

#include <tools/validator-keys/SigningKeys.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace xrpl::tools {

/**
 * The largest file the tool reads besides a key file, and the largest signed
 * list it writes: more than any list document needs.
 */
constexpr std::size_t kMaxFileBytes = 4 * 1024 * 1024;

/**
 * Reads a file of at most `kMaxFileBytes`.
 *
 * @param file The file's path
 * @return The file's contents
 *
 * @throws std::runtime_error if the file cannot be read or is larger
 */
[[nodiscard]] std::string
readFile(std::filesystem::path const& file);

/**
 * Who can read a file the tool writes.
 */
enum class FileMode {
    OwnerOnly,  ///< Mode 0600: a key file, a token, a manifest, a revocation.
    Published,  ///< Mode 0644: a signed list, which is meant to be served.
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
     * @param target The file to replace
     * @param what Names the file in errors: "key file", "output file"
     * @param mode Who can read the target after `commit`
     *
     * @throws std::runtime_error if the target is a symlink or the temporary
     *         file cannot be created
     */
    TempFile(std::filesystem::path target, std::string what, FileMode mode);

    ~TempFile();

    TempFile(TempFile const&) = delete;
    TempFile&
    operator=(TempFile const&) = delete;
    TempFile(TempFile&&) = delete;
    TempFile&
    operator=(TempFile&&) = delete;

    /**
     * Appends @p text to the temporary file.
     *
     * @param text The text to write
     *
     * @throws std::runtime_error if the write fails
     */
    void
    write(std::string_view text);

    /**
     * Syncs the temporary file and renames it over the target.
     *
     * @throws std::runtime_error if the sync or the rename fails
     */
    void
    commit();

    /**
     * Syncs the temporary file and gives it the target's name only if no
     * file, directory or symlink has that name.
     *
     * @return Whether the target was created; false if the name was taken
     *
     * @throws std::runtime_error if the sync fails, or the filesystem cannot
     *         link the file (it has no hard links)
     */
    [[nodiscard]] bool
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
    // Syncs and closes the temporary file, with the target's mode.
    void
    sync();

    // Throws the write error, with the system's reason.
    [[noreturn]] void
    fail() const;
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

}  // namespace xrpl::tools
