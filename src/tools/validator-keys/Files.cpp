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
#include <exception>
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

// Close the directory or file a std::unique_ptr owns. A pointer to ::closedir
// or std::fclose as the deleter type drops their glibc attributes, which gcc
// refuses under -Werror (the ignored-attributes warning).
struct DirCloser
{
    void
    operator()(DIR* d) const noexcept
    {
        std::ignore = ::closedir(d);
    }
};

struct FileCloser
{
    void
    operator()(FILE* f) const noexcept
    {
        std::ignore = std::fclose(f);
    }
};

// Syncs the directory holding @p file, so a rename or create in it reaches
// the disk. Best effort: some filesystems refuse fsync on a directory.
void
syncDirectory(std::filesystem::path const& file)
{
    auto dir = file.parent_path();
    if (dir.empty())
        dir = ".";
    std::unique_ptr<DIR, DirCloser> const d(::opendir(dir.c_str()));
    if (d)
        std::ignore = ::fsync(::dirfd(d.get()));
}

void
createParentDirectory(std::filesystem::path const& file)
{
    auto const parent = file.parent_path();
    if (parent.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (!std::filesystem::is_directory(parent, ec))
        Throw<std::runtime_error>("Cannot create directory: " + parent.string());
}

}  // namespace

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
    // mkstemp creates the file with mode 0600.
    fd_ = ::mkstemp(temp_.data());
    if (fd_ < 0)
        Throw<std::runtime_error>("Cannot write " + what_ + ": " + target_.string());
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
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            Throw<std::runtime_error>("Cannot write " + what_ + ": " + target_.string());
        text.remove_prefix(static_cast<std::size_t>(n));
    }
}

void
TempFile::commit()
{
    // Synced before the rename: a file renamed into place with its data
    // still in the page cache can survive a crash empty.
    bool written =
        ::fsync(fd_) == 0 && (mode_ == FileMode::OwnerOnly || ::fchmod(fd_, kPublishedMode) == 0);
    written = ::close(fd_) == 0 && written;
    fd_ = -1;
    if (!written || ::rename(temp_.c_str(), target_.c_str()) != 0)
        Throw<std::runtime_error>("Cannot write " + what_ + ": " + target_.string());
    committed_ = true;
    syncDirectory(target_);
}

SigningKeys
loadKeyFile(std::filesystem::path const& keyFile)
{
    std::error_code ec;
    auto const text = getFileContents(ec, keyFile);
    if (ec)
        Throw<std::runtime_error>("Failed to open key file: " + keyFile.string());
    json::Value jKeys;
    if (!json::Reader().parse(text, jKeys) || !jKeys.isObject())
        Throw<std::runtime_error>("Unable to parse json key file: " + keyFile.string());
    return SigningKeys::fromJson(jKeys, keyFile.string());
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
    // "x" refuses a file or symlink that exists, so the empty file reserves the
    // name. The key is then written beside it and renamed over it.
    {
        std::unique_ptr<FILE, FileCloser> const reserved(std::fopen(keyFile.c_str(), "wx"));
        if (!reserved)
        {
            if (errno == EEXIST)
            {
                Throw<std::runtime_error>(
                    "Refusing to overwrite existing key file: " + keyFile.string());
            }
            Throw<std::runtime_error>("Cannot write key file: " + keyFile.string());
        }
    }
    try
    {
        TempFile file(keyFile, "key file", FileMode::OwnerOnly);
        file.write(keys.toJson().toStyledString());
        file.commit();
    }
    catch (std::exception const&)
    {
        // The new file holds a key nobody has used, so removing it loses nothing.
        std::error_code ec;
        std::filesystem::remove(keyFile, ec);
        throw;
    }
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
