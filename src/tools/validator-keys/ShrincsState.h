#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl::tools {

/**
 * The counters of stateful SHRINCS keys on this machine, in the file format
 * and directory of xrpld-publisher's `src/shrincs_state.rs`, so the two tools
 * share one directory. A stateful signature that reuses a counter lets anyone
 * who sees both signatures forge, so:
 *
 * - each key has one file, named by its 48-byte SHRINCS key in upper-case hex,
 *   never deleted or replaced, created only in the step that generates its key;
 * - the file holds the public key, the tree structure, the next counter, the
 *   exhausted flag, and the SHA-256 of those four lines;
 * - the next counter is written and synced before the signing code runs, and
 *   the exhausted flag is set and synced before the last counter is used;
 * - an exclusive lock on the directory is held from the read of the counter to
 *   the end of the signature.
 *
 * When the file cannot be trusted (no file, another public key or structure,
 * a bad checksum, a counter past the budget, the exhausted flag, the lock
 * held by another process, or a write that fails), the signer gets no counter
 * and signs on the stateless path.
 */

/**
 * A SHRINCS public key without the XRPL header byte.
 */
using ShrincsKey = std::array<std::uint8_t, 48>;

/**
 * The two structure bytes (shape, depth) of a SHRINCS stateful tree.
 */
using ShrincsStructure = std::array<std::uint8_t, 2>;

/**
 * The counter directory under `$HOME`; `--shrincs-state` names another.
 */
constexpr std::string_view kShrincsStateUnderHome = ".xrplf-alphanet/shrincs-state";

/**
 * Returns `$HOME/.xrplf-alphanet/shrincs-state`.
 *
 * @return The directory, or nothing when `HOME` is not set
 */
[[nodiscard]] std::optional<std::filesystem::path>
defaultShrincsStateDir();

/**
 * Returns how many stateful signatures a tree allows: depth + 1 for an
 * unbalanced tree, 2^depth for a balanced one, and 0 at depth 0.
 *
 * @param structure The tree's structure bytes
 * @return The budget
 */
[[nodiscard]] std::uint64_t
shrincsBudget(ShrincsStructure const& structure);

/**
 * Runs `tmutil` with the arguments and returns what it printed.
 *
 * @throws std::runtime_error if it cannot run or exits with an error
 */
using Tmutil = std::function<std::string(std::vector<std::string> const&)>;

/**
 * Runs the `tmutil` program.
 *
 * @param args The arguments after `tmutil`
 * @return Its standard output
 *
 * @throws std::runtime_error if it cannot run or exits with an error
 */
std::string
runTmutil(std::vector<std::string> const& args);

/**
 * Makes the counter directory, owner-only, and when it is @p realDir excludes
 * it from Time Machine with `tmutil addexclusion`, then checks that
 * `tmutil isexcluded` says so. Another directory, such as a test's, is never
 * passed to tmutil.
 *
 * @param dir The counter directory
 * @param realDir The directory of this machine's real keys
 * @param tmutil Runs one tmutil command
 * @return Whether the exclusion was made
 *
 * @throws std::runtime_error if the directory cannot be made, or tmutil fails
 *         or does not show the directory as excluded
 */
bool
prepareShrincsStateDir(
    std::filesystem::path const& dir,
    std::filesystem::path const& realDir,
    Tmutil const& tmutil);

/**
 * Creates the counter file of a key just generated, with next counter 0.
 *
 * @param dir The counter directory
 * @param key The key's SHRINCS public key
 * @param structure The key's tree
 *
 * @throws std::runtime_error if the file exists, so a counter is never reset,
 *         or cannot be written and synced
 */
void
createShrincsCounter(
    std::filesystem::path const& dir,
    ShrincsKey const& key,
    ShrincsStructure const& structure);

/**
 * A counter taken from the directory, or the reason the signer signs on the
 * stateless path. The directory stays locked until the lease is destroyed,
 * so it is destroyed only after the signature is made.
 */
class ShrincsLease
{
public:
    ShrincsLease(int lockFd, std::optional<std::uint64_t> counter, std::string why);
    ~ShrincsLease();
    ShrincsLease(ShrincsLease const&) = delete;
    ShrincsLease&
    operator=(ShrincsLease const&) = delete;
    ShrincsLease(ShrincsLease&& other) noexcept;
    ShrincsLease&
    operator=(ShrincsLease&&) = delete;

    /**
     * Returns the counter the signer may use.
     *
     * @return The counter, or nothing when the signer signs stateless
     */
    [[nodiscard]] std::optional<std::uint64_t> const&
    counter() const
    {
        return counter_;
    }

    /**
     * Returns one line for the operator: the path the signature takes, and why.
     *
     * @param budget The tree's budget
     * @return The line
     */
    [[nodiscard]] std::string
    describe(std::uint64_t budget) const;

private:
    // The open directory whose lock the lease holds, or -1.
    int lockFd_;
    std::optional<std::uint64_t> counter_;
    std::string why_;
};

/**
 * Takes the next counter of a key, writing its successor before returning it.
 *
 * @param dir The counter directory
 * @param key The key's SHRINCS public key
 * @param structure The key's tree
 * @return The counter, or the reason the signer signs stateless
 */
[[nodiscard]] ShrincsLease
takeShrincsCounter(
    std::filesystem::path const& dir,
    ShrincsKey const& key,
    ShrincsStructure const& structure);

}  // namespace xrpl::tools
