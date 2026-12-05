#pragma once

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/server/Manifest.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::tools {

/**
 * Reads a file no larger than a list document needs.
 *
 * @param file The file's path
 * @return The file's contents
 *
 * @throws std::runtime_error if the file cannot be read or is larger
 */
[[nodiscard]] std::string
readFile(std::filesystem::path const& file);

/**
 * Parses a base64 manifest the way a server reads one in a list: at most
 * `kMaxManifestBase64` characters, and its signatures verify.
 *
 * @param base64 The manifest as base64
 * @return The manifest, or nothing if it is too long or does not
 *         deserialize and verify
 */
[[nodiscard]] std::optional<Manifest>
parseManifest(std::string const& base64);

/**
 * Parses a public key given as hex: 33 bytes with a type byte a server
 * accepts.
 *
 * @param hex The key as hex
 * @return The key, or nothing if @p hex is not one
 */
[[nodiscard]] std::optional<PublicKey>
parseHexKey(std::string const& hex);

/**
 * Decodes canonical base64, or nothing. base64Decode returns partial data for
 * invalid input, so the decoded bytes must encode back to @p data.
 *
 * @param data The base64 text
 * @return The decoded bytes, or nothing if @p data is not canonical base64
 */
[[nodiscard]] std::optional<std::string>
decodeBase64Exact(std::string const& data);

/**
 * Reads a token from a file holding the [validator_token] block as
 * `create_token` prints it. The section header and `#` comment lines are
 * ignored and the base64 lines are joined.
 *
 * @param tokenFile The token file's path
 * @return The token
 *
 * @throws std::runtime_error if the file cannot be read or is not a token
 */
[[nodiscard]] ValidatorToken
loadTokenFile(std::filesystem::path const& tokenFile);

/**
 * Reads a base64 manifest from a file. Comment lines and line breaks are
 * ignored.
 *
 * @param manifestFile The manifest file's path
 * @return The manifest
 *
 * @throws std::runtime_error if the file cannot be read or the manifest does
 *         not deserialize and verify
 */
[[nodiscard]] Manifest
loadManifestFile(std::filesystem::path const& manifestFile);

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
 * @return The list, with the bytes to sign
 *
 * @throws std::runtime_error naming the first failed check
 */
[[nodiscard]] UnsignedList
parseUnsignedList(std::string const& text);

/**
 * Reads and parses an unsigned list file.
 *
 * @param file The list file's path
 * @return The list, with the bytes to sign
 *
 * @throws std::runtime_error if the file cannot be read or fails a check
 */
[[nodiscard]] UnsignedList
loadUnsignedList(std::filesystem::path const& file);

/**
 * Refuses a list a server would take as expired.
 *
 * @param list The list about to be signed
 * @param now Seconds since the XRP Ledger epoch
 *
 * @throws std::runtime_error if @p list's `expiration` is not after @p now
 */
void
requireUnexpired(UnsignedList const& list, std::uint32_t now);

/**
 * Signs the list's bytes.
 *
 * @param list The list to sign
 * @param signingKey The public key of @p signingSecret
 * @param signingSecret The token's signing secret
 * @return The signature as hex
 */
[[nodiscard]] std::string
signList(UnsignedList const& list, PublicKey const& signingKey, SecretKey const& signingSecret);

/**
 * Builds the document a publisher serves.
 *
 * Version 1 is `{blob, manifest, public_key, signature, version}`. Version 2
 * carries the blob and signature inside `blobs_v2`; when @p append is given it
 * must be a version 2 document for the same master key and the new blob is
 * added to it. A server verifies every blob under the newest manifest it has
 * seen for the publisher, so a manifest in @p append, top-level or per entry,
 * whose sequence is not below @p manifestBase64's is refused, and any other
 * manifest must verify for @p masterKey and name a signing key. Every entry's
 * effective manifest (its own, else the top-level one) must be
 * @p manifestBase64: a document holding a blob under an older manifest is
 * refused, and its lists are signed again with the token, without @p append.
 * Every entry's signature must verify under the token's signing key, and the
 * entries are copied. A server ignores a blob whose `sequence` is not above
 * the one it holds, so @p list's must be above every existing blob's.
 *
 * @throws std::runtime_error if @p manifestBase64 does not deserialize and
 *         verify, names no signing key or belongs to another master key than
 *         @p masterKey; or if @p append is not a version 2 document for
 *         @p masterKey, already holds the maximum number of blobs that have
 *         not expired, holds a malformed entry, holds a manifest that does
 *         not deserialize and verify or has no signing key, holds a manifest
 *         for another master key, holds a manifest whose sequence is not
 *         below the token's, holds a blob under an older manifest, holds a
 *         blob whose signature does not verify under the token's signing key,
 *         or holds a blob whose `sequence` is not below @p list's; or if
 *         @p list's `expiration` is not after @p now
 *
 * @param manifestBase64 The token's manifest as base64
 * @param masterKey The publisher's master key
 * @param list The signed list
 * @param signatureHex The list's signature as hex
 * @param version 1 or 2
 * @param append A version 2 document to add the blob to
 * @param now Seconds since the XRP Ledger epoch
 * @return The document
 */
[[nodiscard]] json::Value
makeSignedList(
    std::string const& manifestBase64,
    PublicKey const& masterKey,
    UnsignedList const& list,
    std::string const& signatureHex,
    unsigned version,
    std::optional<json::Value> const& append,
    std::uint32_t now);

/**
 * Returns the time now as seconds since the XRP Ledger epoch.
 *
 * @return The seconds
 *
 * @throws std::runtime_error if the system clock is outside the range of
 *         network time
 */
[[nodiscard]] std::uint32_t
netClockNow();

/**
 * Checks a published list the way a server does before trusting it: the
 * manifest verifies and names the `public_key`, every blob parses, and none
 * has expired at @p now. Blobs are taken in order: a blob's manifest is its
 * entry's own, else the top-level one; the first blob's manifest is held, a
 * later one replaces it only with a higher sequence, and each blob's
 * signature verifies under the held manifest's signing key. Each blob's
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
