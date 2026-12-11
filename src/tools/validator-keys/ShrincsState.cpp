#include <tools/validator-keys/ShrincsState.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/protocol/digest.h>

#include <sys/file.h>
#include <sys/stat.h>

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

// What `tmutil isexcluded` prints first for an item Time Machine does not back up.
constexpr std::string_view kTmutilExcluded = "[Excluded]";

// The shape byte of an unbalanced tree.
constexpr std::uint8_t kUnbalanced = 0x00;

struct Record
{
    ShrincsKey key{};
    ShrincsStructure structure{};
    std::uint64_t nextCounter = 0;
    bool exhausted = false;
};

[[nodiscard]] std::string
sha256Hex(std::string const& text)
{
    Sha256Hasher h;
    h(text.data(), text.size());
    auto const digest = static_cast<Sha256Hasher::result_type>(h);
    return strHex(digest.begin(), digest.end());
}

[[nodiscard]] std::string
encode(Record const& r)
{
    std::string body = "public_key=" + strHex(r.key.begin(), r.key.end()) + "\n" +
        "structure=" + strHex(r.structure.begin(), r.structure.end()) + "\n" +
        "next_counter=" + std::to_string(r.nextCounter) + "\n" +
        "exhausted=" + (r.exhausted ? "true" : "false") + "\n";
    return body + "sha256=" + sha256Hex(body) + "\n";
}

// The bytes of an exact-size hex value, or nothing.
template <std::size_t N>
[[nodiscard]] std::optional<std::array<std::uint8_t, N>>
fixedHex(std::string_view hex)
{
    auto const bytes = strUnHex(std::string(hex));
    if (!bytes || bytes->size() != N)
        return std::nullopt;
    std::array<std::uint8_t, N> out{};
    std::memcpy(out.data(), bytes->data(), N);
    return out;
}

// The record of a file's text; nothing when a line is missing or malformed or
// the checksum does not match the four lines above it.
[[nodiscard]] std::optional<Record>
decode(std::string const& text)
{
    auto const at = text.rfind("sha256=");
    if (at == std::string::npos)
        return std::nullopt;
    std::string const body = text.substr(0, at);
    std::string_view sum = std::string_view(text).substr(at + 7);
    while (!sum.empty() && (sum.back() == '\n' || sum.back() == '\r' || sum.back() == ' '))
        sum.remove_suffix(1);
    if (sha256Hex(body) != sum)
        return std::nullopt;

    std::vector<std::string_view> lines;
    std::string_view rest = body;
    while (!rest.empty())
    {
        auto const end = rest.find('\n');
        lines.push_back(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
    }
    if (lines.size() != 4)
        return std::nullopt;
    auto const value =
        [&lines](std::size_t i, std::string_view name) -> std::optional<std::string_view> {
        auto const line = lines[i];
        if (!line.starts_with(name) || line.size() <= name.size() || line[name.size()] != '=')
            return std::nullopt;
        return line.substr(name.size() + 1);
    };

    Record r;
    auto const key = value(0, "public_key");
    auto const structure = value(1, "structure");
    auto const next = value(2, "next_counter");
    auto const exhausted = value(3, "exhausted");
    if (!key || !structure || !next || !exhausted)
        return std::nullopt;
    auto const keyBytes = fixedHex<48>(*key);
    auto const structureBytes = fixedHex<2>(*structure);
    if (!keyBytes || !structureBytes)
        return std::nullopt;
    r.key = *keyBytes;
    r.structure = *structureBytes;
    auto const [end, ec] =
        std::from_chars(next->data(), next->data() + next->size(), r.nextCounter);
    if (ec != std::errc{} || end != next->data() + next->size())
        return std::nullopt;
    if (*exhausted != "true" && *exhausted != "false")
        return std::nullopt;
    r.exhausted = *exhausted == "true";
    return r;
}

[[nodiscard]] std::filesystem::path
fileOf(std::filesystem::path const& dir, ShrincsKey const& key)
{
    return dir / strHex(key.begin(), key.end());
}

[[nodiscard]] std::string
errnoText()
{
    return std::generic_category().message(errno);
}

// Writes all of @p text to @p fd and syncs it. Returns false on any failure.
[[nodiscard]] bool
writeAndSync(int fd, std::string const& text)
{
    std::size_t done = 0;
    while (done < text.size())
    {
        auto const n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        done += static_cast<std::size_t>(n);
    }
    return ::fsync(fd) == 0;
}

[[nodiscard]] bool
syncDir(std::filesystem::path const& dir)
{
    int const fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool const ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
}

// Writes @p record through a temporary file that is synced, renamed over the
// counter file, and then the directory synced, so the file holds either the
// old or the new record. Returns the error, or an empty string.
[[nodiscard]] std::string
writeSynced(
    std::filesystem::path const& dir,
    std::filesystem::path const& file,
    Record const& record)
{
    auto const tmp = std::filesystem::path(file).replace_extension("tmp");
    int const fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return "write " + file.string() + ": " + errnoText();
    bool const written = writeAndSync(fd, encode(record));
    ::close(fd);
    if (!written || ::rename(tmp.c_str(), file.c_str()) != 0 || !syncDir(dir))
        return "write " + file.string() + ": " + errnoText();
    return {};
}

[[nodiscard]] std::optional<std::string>
readSmallFile(std::filesystem::path const& file)
{
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (f == nullptr)
        return std::nullopt;
    std::string text;
    std::array<char, 512> buf{};
    std::size_t n = 0;
    // A counter file is about 250 bytes; a larger one is not one.
    while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0 && text.size() < 4096)
        text.append(buf.data(), n);
    std::fclose(f);
    return text;
}

// Quotes @p s for a POSIX shell.
[[nodiscard]] std::string
shellQuote(std::string const& s)
{
    std::string out = "'";
    for (char const c : s)
    {
        if (c == '\'')
        {
            out += "'\\''";
        }
        else
        {
            out += c;
        }
    }
    return out + "'";
}

}  // namespace

std::optional<std::filesystem::path>
defaultShrincsStateDir()
{
    auto const* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0')
        return std::nullopt;
    return std::filesystem::path(home) / kShrincsStateUnderHome;
}

std::uint64_t
shrincsBudget(ShrincsStructure const& structure)
{
    auto const depth = structure[1];
    if (depth == 0)
        return 0;
    if (structure[0] == kUnbalanced)
        return std::uint64_t{depth} + 1;
    // A balanced tree of depth 64 has 2^64 leaves; a u64 counter reaches all but the last.
    return depth >= 64 ? std::numeric_limits<std::uint64_t>::max() : std::uint64_t{1} << depth;
}

std::string
runTmutil(std::vector<std::string> const& args)
{
    std::string command = "tmutil";
    for (auto const& a : args)
        command += " " + shellQuote(a);
    std::FILE* p = ::popen(command.c_str(), "r");
    if (p == nullptr)
        Throw<std::runtime_error>("cannot run tmutil: " + errnoText());
    std::string out;
    std::array<char, 512> buf{};
    std::size_t n = 0;
    while ((n = std::fread(buf.data(), 1, buf.size(), p)) > 0)
        out.append(buf.data(), n);
    if (::pclose(p) != 0)
        Throw<std::runtime_error>(command + " failed");
    return out;
}

bool
prepareShrincsStateDir(
    std::filesystem::path const& dir,
    std::filesystem::path const& realDir,
    Tmutil const& tmutil)
{
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec)
        Throw<std::runtime_error>("mkdir " + dir.string() + ": " + ec.message());
    // Owner-only, as the publisher makes it.
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all, ec);
    if (ec)
        Throw<std::runtime_error>("chmod " + dir.string() + ": " + ec.message());
    if (dir != realDir)
        return false;
    tmutil({"addexclusion", dir.string()});
    auto shown = tmutil({"isexcluded", dir.string()});
    auto const first = shown.find_first_not_of(" \t\r\n");
    if (first == std::string::npos ||
        std::string_view(shown).substr(first).rfind(kTmutilExcluded, 0) != 0)
    {
        Throw<std::runtime_error>(
            "tmutil isexcluded " + dir.string() + " printed \"" + shown +
            "\": the counter directory is not excluded from Time Machine");
    }
    return true;
}

void
createShrincsCounter(
    std::filesystem::path const& dir,
    ShrincsKey const& key,
    ShrincsStructure const& structure)
{
    auto const file = fileOf(dir, key);
    int const fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        Throw<std::runtime_error>("create " + file.string() + ": " + errnoText());
    bool const written = writeAndSync(fd, encode(Record{.key = key, .structure = structure}));
    ::close(fd);
    if (!written || !syncDir(dir))
        Throw<std::runtime_error>("create " + file.string() + ": " + errnoText());
}

ShrincsLease::ShrincsLease(int lockFd, std::optional<std::uint64_t> counter, std::string why)
    : lockFd_(lockFd), counter_(counter), why_(std::move(why))
{
}

ShrincsLease::~ShrincsLease()
{
    // Closing the descriptor releases its lock.
    if (lockFd_ >= 0)
        ::close(lockFd_);
}

ShrincsLease::ShrincsLease(ShrincsLease&& other) noexcept
    : lockFd_(std::exchange(other.lockFd_, -1))
    , counter_(std::move(other.counter_))
    , why_(std::move(other.why_))
{
}

std::string
ShrincsLease::describe(std::uint64_t budget) const
{
    if (counter_)
        return "stateful, counter " + std::to_string(*counter_) + " of " + std::to_string(budget);
    return "stateless: " + why_;
}

ShrincsLease
takeShrincsCounter(
    std::filesystem::path const& dir,
    ShrincsKey const& key,
    ShrincsStructure const& structure)
{
    int const lock = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (lock < 0)
        return {-1, std::nullopt, "no counter directory " + dir.string() + ": " + errnoText()};
    if (::flock(lock, LOCK_EX | LOCK_NB) != 0)
    {
        ::close(lock);
        return {-1, std::nullopt, "another process holds the lock on " + dir.string()};
    }
    auto const stateless = [lock](std::string why) {
        return ShrincsLease{lock, std::nullopt, std::move(why)};
    };

    auto const file = fileOf(dir, key);
    auto const text = readSmallFile(file);
    if (!text)
        return stateless("no counter file " + file.string() + ": " + errnoText());
    auto const record = decode(*text);
    if (!record)
        return stateless(file.string() + " fails its checksum");
    if (record->key != key)
        return stateless(file.string() + " holds another public key");
    if (record->structure != structure)
        return stateless(file.string() + " holds another tree shape");
    auto const budget = shrincsBudget(structure);
    if (record->exhausted)
        return stateless("every counter of " + file.string() + " is used");
    if (record->nextCounter >= budget)
    {
        return stateless(
            file.string() + " has counter " + std::to_string(record->nextCounter) +
            " past the budget of " + std::to_string(budget));
    }

    auto const counter = record->nextCounter;
    Record next = *record;
    next.nextCounter = counter + 1;
    next.exhausted = counter + 1 == budget;
    if (auto const error = writeSynced(dir, file, next); !error.empty())
        return stateless(error);
    return {lock, counter, {}};
}

}  // namespace xrpl::tools
