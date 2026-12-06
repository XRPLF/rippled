#include <tools/validator-keys/Files.h>

#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>

#include <sys/stat.h>

#include <dirent.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace xrpl::tools {

namespace {

constexpr auto kPublishedMode = 0644;

// Closes the directory a std::unique_ptr owns. A pointer to ::closedir as the
// deleter type drops its glibc attributes, which gcc refuses under -Werror
// (the ignored-attributes warning).
struct DirCloser
{
    void
    operator()(DIR* d) const noexcept
    {
        std::ignore = ::closedir(d);
    }
};

// Syncs the directory holding the file, so a rename or create in it reaches
// the disk. Best effort: some filesystems refuse fsync on a directory.
void
syncDirectory(std::filesystem::path const& file)
{
    auto dir = file.parent_path();
    if (dir.empty())
        dir = ".";
    std::unique_ptr<DIR, DirCloser> const d(::opendir(dir.c_str()));
    // No test that also runs as root makes a directory the tool has just
    // written in fail to open.
    if (d)  // LCOV_EXCL_BR_LINE
        std::ignore = ::fsync(::dirfd(d.get()));
}

// Creates the directory of the file with the directories above it that are
// missing. A directory created here holds a key file, so mkdir gives it a
// mode only its owner can use; one that exists keeps its mode.
void
createParentDirectory(std::filesystem::path const& file)
{
    constexpr auto kOwnerOnlyDirectory = 0700;
    std::filesystem::path dir;
    for (auto const& part : file.parent_path())
    {
        dir /= part;
        // A failure shows below: the path is then not a directory.
        std::ignore = ::mkdir(dir.c_str(), kOwnerOnlyDirectory);
    }
    std::error_code ec;
    if (!dir.empty() && !std::filesystem::is_directory(dir, ec))
        Throw<std::runtime_error>("Cannot create directory: " + dir.string());
}

// The system's reason for the last failed call.
[[nodiscard]] std::string
systemReason()
{
    return std::error_code(errno, std::generic_category()).message();
}

}  // namespace

std::string
readFile(std::filesystem::path const& file)
{
    std::error_code ec;
    auto text = getFileContents(ec, file, kMaxFileBytes);
    if (ec == std::errc::file_too_large)
    {
        Throw<std::runtime_error>(
            "File is larger than " + std::to_string(kMaxFileBytes) + " bytes: " + file.string());
    }
    if (ec)
        Throw<std::runtime_error>("Failed to open file: " + file.string() + ": " + ec.message());
    return text;
}

TempFile::TempFile(std::filesystem::path target, std::string what, FileMode mode)
    : target_(std::move(target))
    , what_(std::move(what))
    , temp_(target_.string() + ".XXXXXX")
    , mode_(mode)
{
    // rename would replace the link with a regular file and leave the
    // linked file unchanged.
    if (std::filesystem::is_symlink(target_))
        Throw<std::runtime_error>("Refusing to write through a symlink: " + target_.string());
    // A rename over a directory fails, and only after the caller's other
    // work is done; refuse it before that work.
    if (std::filesystem::is_directory(target_))
    {
        errno = EISDIR;
        fail();
    }
    // mkstemp creates the file with mode 0600.
    fd_ = ::mkstemp(temp_.data());
    if (fd_ < 0)
        fail();
}

TempFile::~TempFile()
{
    if (fd_ >= 0)
        ::close(fd_);
    if (!committed_)
    {
        std::error_code ec;
        std::filesystem::remove(temp_, ec);
    }
}

void
TempFile::write(std::string_view text)
{
    while (!text.empty())
    {
        auto const n = ::write(fd_, text.data(), text.size());
        // A signal can interrupt a write before it moves a byte; no test
        // times one.
        // LCOV_EXCL_START
        if (n < 0 && errno == EINTR)
            continue;
        // LCOV_EXCL_STOP
        if (n <= 0)
            fail();
        text.remove_prefix(static_cast<std::size_t>(n));
    }
}

void
TempFile::fail() const
{
    Throw<std::runtime_error>(
        "Cannot write " + what_ + ": " + target_.string() + ": " + systemReason());
}

void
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
    if (!written)  // LCOV_EXCL_BR_LINE
        fail();    // LCOV_EXCL_LINE
}

void
TempFile::commit()
{
    sync();
    if (::rename(temp_.c_str(), target_.c_str()) != 0)
        fail();
    committed_ = true;
    syncDirectory(target_);
}

bool
TempFile::commitNew()
{
    sync();
    // link fails when the target exists, a dangling symlink included, so
    // the target appears complete or not at all.
    if (::link(temp_.c_str(), target_.c_str()) != 0)
    {
        if (errno == EEXIST)
            return false;
        fail();
    }
    // The file must keep one name only: a second one would be a copy of a
    // key file that nobody knows about.
    // No test makes the removal of the name just linked from fail.
    if (::unlink(temp_.c_str()) != 0)  // LCOV_EXCL_BR_LINE
        fail();                        // LCOV_EXCL_LINE
    committed_ = true;
    syncDirectory(target_);
    return true;
}

SigningKeys
loadKeyFile(std::filesystem::path const& keyFile)
{
    auto const text = readFile(keyFile);
    json::Value jKeys;
    json::Reader reader;
    bool const parsed = reader.parse(text, jKeys);
    if (!parsed || !jKeys.isObject())
        Throw<std::runtime_error>("Unable to parse json key file: " + keyFile.string());
    try
    {
        return SigningKeys::fromJson(jKeys);
    }
    // fromJson throws only std::runtime_error, so no other type passes here.
    catch (std::runtime_error const& e)  // LCOV_EXCL_BR_LINE
    {
        Throw<std::runtime_error>("Key file '" + keyFile.string() + "': " + e.what());
    }
}

void
saveKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys)
{
    createParentDirectory(keyFile);
    TempFile file(keyFile, "key file", FileMode::OwnerOnly);
    file.write(keys.toJson().toStyledString());
    file.commit();
}

void
createKeyFile(std::filesystem::path const& keyFile, SigningKeys const& keys)
{
    createParentDirectory(keyFile);
    bool created = false;
    // A symlink is an existing target here, so TempFile's own refusal of one
    // is not reached.
    if (!std::filesystem::exists(std::filesystem::symlink_status(keyFile)))
    {
        TempFile file(keyFile, "key file", FileMode::OwnerOnly);
        file.write(keys.toJson().toStyledString());
        created = file.commitNew();
    }
    if (!created)
        Throw<std::runtime_error>("Refusing to overwrite existing key file: " + keyFile.string());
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
