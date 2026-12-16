#include <tools/validator-keys/Files.h>

#include <tools/validator-keys/Error.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/server/Manifest.h>

#include <boost/algorithm/string.hpp>

#include <sys/stat.h>

#include <dirent.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

constexpr auto kPublishedMode = 0644;

/**
 * Closes the directory a std::unique_ptr owns. A pointer to ::closedir as the
 * deleter type drops its glibc attributes, which gcc refuses under -Werror
 * (the ignored-attributes warning).
 */
struct DirCloser
{
    void
    operator()(DIR* handle) const noexcept
    {
        std::ignore = ::closedir(handle);
    }
};

/**
 * Syncs the directory holding the file, so a rename or create in it reaches
 * the disk. Best effort: some filesystems refuse fsync on a directory.
 */
void
syncDirectory(std::filesystem::path const& file)
{
    auto dir = file.parent_path();
    if (dir.empty())
        dir = ".";
    std::unique_ptr<DIR, DirCloser> const handle(::opendir(dir.c_str()));
    // No test that also runs as root makes a directory the tool has just
    // written in fail to open.
    if (handle)  // LCOV_EXCL_BR_LINE
        std::ignore = ::fsync(::dirfd(handle.get()));
}

/**
 * Creates the directory of the file with the directories above it that are
 * missing. A directory created here holds a key file, so mkdir gives it a
 * mode only its owner can use; one that exists keeps its mode.
 */
[[nodiscard]] Expected<void>
createParentDirectory(std::filesystem::path const& file)
{
    constexpr auto ownerOnlyDirectory = 0700;
    std::filesystem::path dir;
    for (auto const& part : file.parent_path())
    {
        dir /= part;
        // A failure shows below: the path is then not a directory.
        std::ignore = ::mkdir(dir.c_str(), ownerOnlyDirectory);
    }
    if (std::error_code error; !dir.empty() && !std::filesystem::is_directory(dir, error))
        return runtimeError(std::format("Cannot create directory: {}", dir.string()));
    return {};
}

/**
 * The system's reason for the last failed call.
 */
[[nodiscard]] std::string
systemReason()
{
    return std::error_code(errno, std::generic_category()).message();
}

/**
 * The error of a file that cannot be written, with the system's reason for
 * the last failed call.
 */
[[nodiscard]] std::unexpected<Error>
writeError(std::string_view what, std::filesystem::path const& target)
{
    return runtimeError(
        std::format("Cannot write {}: {}: {}", what, target.string(), systemReason()));
}

/**
 * The error of a file that is not created because its name is taken.
 */
[[nodiscard]] std::unexpected<Error>
overwriteError(std::string_view what, std::filesystem::path const& target)
{
    return runtimeError(
        std::format("Refusing to overwrite existing {}: {}", what, target.string()));
}

/**
 * The base64 lines of a config-style block, without its section header or
 * comment lines.
 */
[[nodiscard]] std::vector<std::string>
base64Lines(std::string_view text)
{
    std::vector<std::string> lines;
    boost::split(lines, text, boost::is_any_of("\n"));
    for (auto& line : lines)
        boost::trim(line);
    std::erase_if(lines, [](std::string const& line) {
        return line.empty() || line.front() == '#' || line.front() == '[';
    });
    return lines;
}

}  // namespace

Expected<std::string>
readFile(std::filesystem::path const& file)
{
    std::error_code error;
    auto text = getFileContents(error, file, kMaxFileBytes);
    if (error == std::errc::file_too_large)
    {
        return runtimeError(
            std::format("File is larger than {} bytes: {}", kMaxFileBytes, file.string()));
    }
    if (error)
    {
        return runtimeError(
            std::format("Failed to open file: {}: {}", file.string(), error.message()));
    }
    return text;
}

std::optional<json::Value>
parseJson(std::string const& text)
{
    json::Value value;
    if (!json::Reader().parse(text, value))
        return std::nullopt;
    return value;
}

Expected<ValidatorToken>
loadTokenFile(std::filesystem::path const& tokenFile)
{
    auto const text = readFile(tokenFile);
    if (!text)
        return std::unexpected(text.error());
    auto const token = loadValidatorToken(base64Lines(*text));
    if (!token)
        return runtimeError(std::format("Not a validator token: {}", tokenFile.string()));
    return *token;
}

Expected<Manifest>
loadManifestFile(std::filesystem::path const& manifestFile)
{
    auto const text = readFile(manifestFile);
    if (!text)
        return std::unexpected(text.error());
    auto manifest = parseManifest(boost::join(base64Lines(*text), ""));
    if (!manifest)
        return runtimeError(std::format("Not a valid manifest: {}", manifestFile.string()));
    return std::move(*manifest);
}

TempFile::TempFile(
    std::filesystem::path target,
    std::string what,
    std::string temp,
    FileMode mode,
    int fd)
    : target_(std::move(target))
    , what_(std::move(what))
    , temp_(std::move(temp))
    , mode_(mode)
    , fd_(fd)
{
}

// The file moved from holds no descriptor and counts as committed, so its
// destructor closes nothing and removes nothing.
TempFile::TempFile(TempFile&& other) noexcept
    : target_(std::move(other.target_))
    , what_(std::move(other.what_))
    , temp_(std::move(other.temp_))
    , mode_(other.mode_)
    , fd_(std::exchange(other.fd_, -1))
    , committed_(std::exchange(other.committed_, true))
{
}

Expected<TempFile>
TempFile::create(std::filesystem::path target, std::string what, FileMode mode)
{
    // A rename would replace the link with a regular file and leave the
    // linked file unchanged.
    if (std::filesystem::is_symlink(target))
    {
        return runtimeError(
            std::format("Refusing to write through a symlink: {}", target.string()));
    }
    // A rename over a directory fails, and only after the caller's other
    // work is done; refuse it before that work.
    if (std::filesystem::is_directory(target))
    {
        errno = EISDIR;
        return writeError(what, target);
    }
    auto temp = std::format("{}.XXXXXX", target.string());
    // The mkstemp call creates the file so that only its owner can read or write it.
    int const fd = ::mkstemp(temp.data());
    if (fd < 0)
        return writeError(what, target);
    return TempFile(std::move(target), std::move(what), std::move(temp), mode, fd);
}

TempFile::~TempFile()
{
    if (fd_ >= 0)
        ::close(fd_);
    if (!committed_)
    {
        std::error_code error;
        std::filesystem::remove(temp_, error);
    }
}

Expected<void>
TempFile::write(std::string_view text)
{
    while (!text.empty())
    {
        auto const count = ::write(fd_, text.data(), text.size());
        // A signal can interrupt a write before it moves a byte; no test
        // times one.
        // LCOV_EXCL_START
        if (count < 0 && errno == EINTR)
            continue;
        // LCOV_EXCL_STOP
        if (count <= 0)
            return writeError(what_, target_);
        text.remove_prefix(unsafeCast<std::size_t>(count));
    }
    return {};
}

Expected<void>
TempFile::sync()
{
    // Synced before it gets its name: a file put in place with its data
    // still in the page cache can survive a crash empty.
    // These calls fail on a file the tool has just written only when the disk
    // does; no test makes one fail, so their failure branches are not judged.
    bool written = ::fsync(fd_) == 0;  // LCOV_EXCL_BR_LINE
    if (mode_ == FileMode::Published)
        written = ::fchmod(fd_, kPublishedMode) == 0 && written;  // LCOV_EXCL_BR_LINE
    written = ::close(fd_) == 0 && written;                       // LCOV_EXCL_BR_LINE
    fd_ = -1;
    if (!written)                           // LCOV_EXCL_BR_LINE
        return writeError(what_, target_);  // LCOV_EXCL_LINE
    return {};
}

Expected<void>
TempFile::commit()
{
    // sync() fails only when the disk does; no test makes it fail.
    if (auto const synced = sync(); !synced)     // LCOV_EXCL_BR_LINE
        return std::unexpected(synced.error());  // LCOV_EXCL_LINE
    if (::rename(temp_.c_str(), target_.c_str()) != 0)
        return writeError(what_, target_);
    committed_ = true;
    syncDirectory(target_);
    return {};
}

Expected<void>
TempFile::commitNew()
{
    // sync() fails only when the disk does; no test makes it fail.
    if (auto const synced = sync(); !synced)     // LCOV_EXCL_BR_LINE
        return std::unexpected(synced.error());  // LCOV_EXCL_LINE
    // A link fails when the target exists, a dangling symlink included, so
    // the target appears complete or not at all.
    if (::link(temp_.c_str(), target_.c_str()) != 0)
    {
        if (errno == EEXIST)
            return overwriteError(what_, target_);
        return writeError(what_, target_);
    }
    // The file must keep one name only: a second one would be a copy of a
    // key file that nobody knows about.
    // No test makes the removal of the name just linked from fail.
    if (::unlink(temp_.c_str()) != 0)       // LCOV_EXCL_BR_LINE
        return writeError(what_, target_);  // LCOV_EXCL_LINE
    committed_ = true;
    syncDirectory(target_);
    return {};
}

Expected<SigningKeys>
loadKeyFile(std::filesystem::path const& keyFile)
{
    auto const text = readFile(keyFile);
    if (!text)
        return std::unexpected(text.error());
    auto const contents = parseJson(*text);
    if (!contents || !contents->isObject())
    {
        return runtimeError(std::format("Unable to parse json key file: {}", keyFile.string()));
    }
    auto keys = SigningKeys::fromJson(*contents);
    if (!keys)
    {
        return runtimeError(
            std::format("Key file '{}': {}", keyFile.string(), keys.error().message));
    }
    return keys;
}

Expected<void>
saveKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys)
{
    if (auto const created = createParentDirectory(keyFile); !created)
        return std::unexpected(created.error());
    auto file = TempFile::create(keyFile, "key file", FileMode::OwnerOnly);
    if (!file)
        return std::unexpected(file.error());
    if (auto const written = file->write(keys.toJson().toStyledString()); !written)
        return std::unexpected(written.error());
    return file->commit();
}

Expected<void>
createKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys)
{
    if (auto const created = createParentDirectory(keyFile); !created)
        return std::unexpected(created.error());
    // A symlink is an existing target here, so TempFile's own refusal of one
    // is not reached.
    if (std::filesystem::exists(std::filesystem::symlink_status(keyFile)))
        return overwriteError("key file", keyFile);
    auto file = TempFile::create(keyFile, "key file", FileMode::OwnerOnly);
    if (!file)
        return std::unexpected(file.error());
    if (auto const written = file->write(keys.toJson().toStyledString()); !written)
        return std::unexpected(written.error());
    return file->commitNew();
}

std::filesystem::path
defaultKeyFile(std::filesystem::path const& home)
{
    auto keyFile = home / ".xrpld" / "validator-keys.json";
    auto legacy = home / ".ripple" / "validator-keys.json";
    if (!std::filesystem::exists(keyFile) && std::filesystem::exists(legacy))
        return legacy;
    return keyFile;
}

}  // namespace xrpl::tools
