#pragma once

#include <tools/validator-keys/Error.h>

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::tools {

/**
 * The version of a signed list document that holds one blob.
 */
inline constexpr unsigned kListVersion1 = 1;

/**
 * The version of a signed list document that holds its blobs in `blobs_v2`.
 */
inline constexpr unsigned kListVersion2 = 2;

/**
 * A version 2 document holds at most this many blobs.
 */
inline constexpr std::size_t kMaxBlobs = 5;

/**
 * A validator list before it is signed: the bytes the signing key signs, and
 * the fields checked before signing.
 */
struct UnsignedList
{
    /**
     * The list as json::to_string writes it: one line, keys in sorted order.
     */
    std::string bytes;
    std::uint32_t sequence = 0;              ///< The list's `sequence`.
    std::optional<std::uint32_t> effective;  ///< The list's `effective`, if given.
    std::uint32_t expiration = 0;            ///< The list's `expiration`.
    std::vector<PublicKey> validators;       ///< Master keys of the listed validators.
};

/**
 * Parses an unsigned list and checks its fields the way a server does:
 * `sequence`, `expiration` and an optional `effective` are integers a server
 * reads as Int, `effective` is earlier than `expiration`, and every entry of
 * `validators` has a `validation_public_key` that is a hex public key listed
 * once and, if present, a `manifest` for that key.
 *
 * @param text The list as JSON text
 * @return The list, with the bytes to sign, or an error that names the first
 *         failed check
 */
[[nodiscard]] Expected<UnsignedList>
parseUnsignedList(std::string const& text);

/**
 * Reads and parses an unsigned list file.
 *
 * @param file The list file's path
 * @return The list, with the bytes to sign, or an error if the file cannot
 *         be read or fails a check
 */
[[nodiscard]] Expected<UnsignedList>
loadUnsignedList(std::filesystem::path const& file);

/**
 * Refuses a list a server would take as expired.
 *
 * @param list The list about to be signed
 * @param now Seconds since the XRP Ledger epoch
 * @return Nothing, or an error if @p list's `expiration` is not after @p now
 */
[[nodiscard]] Expected<void>
requireUnexpired(UnsignedList const& list, std::uint32_t now);

/**
 * Builds the document a publisher serves.
 *
 * Version 1 is `{blob, manifest, public_key, signature, version}`. Version 2
 * carries the blob and signature inside `blobs_v2`. With @p append, the new
 * blob is added to that version 2 document: its blobs that have not expired
 * are copied, and every one of them must be signed under @p manifest, since a
 * server verifies every blob under the newest manifest it has seen.
 *
 * @param manifest The token's manifest
 * @param list The signed list
 * @param signatureHex The list's signature as hex
 * @param version 1 or 2
 * @param append A version 2 document to add the blob to
 * @param now Seconds since the XRP Ledger epoch
 * @return The document, or an error if @p manifest names no signing key; if
 *         @p list's `expiration` is not after @p now; or if @p append is not
 *         a version 2 document of the same master key, holds a malformed
 *         entry, a manifest that is not older than @p manifest, a blob under
 *         an older manifest, a blob whose signature does not verify, a blob
 *         whose `sequence` is not below @p list's, or the most blobs a
 *         document can hold
 */
[[nodiscard]] Expected<json::Value>
makeSignedList(
    Manifest const& manifest,
    UnsignedList const& list,
    std::string const& signatureHex,
    unsigned version,
    std::optional<json::Value> const& append,
    std::uint32_t now);

/**
 * Checks a published list the way a server does before trusting it: the
 * manifest verifies and names the `public_key`, every blob parses, and none
 * has expired at @p now.
 *
 * A blob applies its entry's own manifest, else the top-level one. The
 * document's manifests are the top-level one and each blob's own: a server
 * verifies under the newest manifest it holds, so every blob's signature must
 * verify under the newest of them, the first blob must apply a manifest of
 * that sequence, and no other manifest may have that sequence. Each blob's
 * sequence must be above the previous parsed blob's.
 *
 * @param list The document as served
 * @param expectedRoster When set, every blob must list exactly these master
 *                       keys
 * @param expectedKey When set, the manifest's master key must be this key
 * @param now Seconds since the XRP Ledger epoch
 *
 * @return A report with `ok`, `errors`, the keys and sequences found, and one
 *         entry per blob
 */
[[nodiscard]] json::Value
verifyList(
    json::Value const& list,
    std::optional<UnsignedList> const& expectedRoster,
    std::optional<PublicKey> const& expectedKey,
    std::uint32_t now);

}  // namespace xrpl::tools
