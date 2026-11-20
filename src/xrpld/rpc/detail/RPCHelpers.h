#pragma once

#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>  // IWYU pragma: keep
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/server/NetworkOPs.h>

#include <rpcspec/Errors.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace xrpl {

class ReadView;

namespace rpc {

struct JsonContext;

/**
 * @brief Gets the start hint for traversing account objects.
 *
 * This function retrieves a hint value from the specified ledger entry (SLE)
 * that can be used to optimize traversal of account objects for the given
 * account ID.
 *
 * @param sle Shared pointer to the ledger entry (SLE) defined by the marker
 * passed into the RPC.
 * @param accountID The ID of the account whose objects are being traversed.
 * @return A 64-bit unsigned integer representing the start hint for traversal.
 */
std::uint64_t
getStartHint(SLE::ConstRef sle, AccountID const& accountID);

/**
 * @brief Gets the page of an account's owner directory that holds a ledger entry.
 *
 * Unlike getStartHint, this reads the directory, so the page is correct however
 * the entry links to the account (for example through sfDestinationNode), and
 * passes isOnOwnerDirPage.
 *
 * @param ledger The ledger view the entry was read from.
 * @param sle The ledger entry, which must be in the account's owner directory.
 * @param accountID The account whose owner directory holds the entry.
 * @return The page holding the entry: the page getStartHint names if it holds the entry, else the
 *         page another of its node fields names. getStartHint reads a trust line's sfLowNode or
 *         sfHighNode for the account's side, or sfOwnerNode, as page 0 when absent; the other
 *         node fields, such as sfDestinationNode, are read only when present.
 */
std::uint64_t
getOwnerDirPage(ReadView const& ledger, SLE::ConstRef sle, AccountID const& accountID);

/**
 * @brief Tests if a page of an account's owner directory holds an entry.
 *
 * @param ledger The ledger view to read the page from.
 * @param accountID The account whose owner directory is read.
 * @param key The key of the entry to look for.
 * @param page The page number within the owner directory.
 * @return true if the page exists and holds the key, false otherwise.
 */
bool
isOnOwnerDirPage(
    ReadView const& ledger,
    AccountID const& accountID,
    UInt256 const& key,
    std::uint64_t page);

/**
 * @brief Tests if a ledger entry (SLE) is owned by the specified account.
 *
 * Determines whether the given SLE is related to or owned by the provided
 * account ID within the context of the specified ledger.
 *
 * @param ledger The ledger view used to search for the SLE.
 * @param sle Shared pointer to the SLE to test for ownership.
 * @param accountID The account being tested for SLE ownership.
 * @return true if the SLE is owned by the account, false otherwise.
 */
bool
isRelatedToAccount(ReadView const& ledger, SLE::ConstRef sle, AccountID const& accountID);

/**
 * @brief Splits an account marker into the entry to start after and its start hint.
 *
 * A marker is a comma-separated index, read as hex, and start hint, read as a decimal integer up
 * to the next comma, optionally with a leading `+`.
 *
 * @param marker The marker passed into the RPC.
 * @return The index and start hint, or nullopt if the marker does not parse.
 */
[[nodiscard]] std::optional<std::pair<uint256, std::uint64_t>>
parseAccountMarker(std::string_view marker);

/**
 * @brief The charge for an owner directory walk by account_currencies or noripple_check.
 *
 * @param entries How many entries the walk inspected.
 * @return Medium for at most tuning::kOwnerDirWalkMediumEntries entries, heavy for more.
 */
[[nodiscard]] resource::Charge
ownerDirWalkCharge(std::size_t entries);

/**
 * @brief Builds the account marker parseAccountMarker reads.
 *
 * @param key The index of the entry to resume after.
 * @param page The owner directory page holding it.
 * @return The marker, as `<key>,<page>`.
 */
[[nodiscard]] std::string
formatAccountMarker(UInt256 const& key, std::uint64_t page);

/**
 * @brief Checks whether an SField is a UINT64 sf*Node owner-directory
 *        page-hint field probed by `isRelatedToAccount`.
 *
 * @param field The SField to test.
 * @return true if the field is one of the owner-directory page-hint
 *         fields, false otherwise.
 */
bool
isOwnerDirNodeField(SField const& field);

/**
 * @brief Parses an array of account IDs from a JSON value.
 *
 * Extracts and returns a set of AccountID objects from the provided JSON array.
 *
 * @param jvArray The JSON value containing an array of account IDs.
 * @return A HashSet containing the parsed AccountID objects.
 */
HardenedHashSet<AccountID>
parseAccountIds(json::Value const& jvArray);

/**
 * @brief Resource charge for an (un)subscribe request naming accounts and MPT
 * issuances.
 *
 * One reference RPC fee per tuning::kSubscriptionsPerReferenceFee entries, so
 * the charge grows with the subscription-map work the request causes.
 *
 * @param entryCount The number of accounts and MPT issuances named by the
 * request.
 * @return The charge for the request.
 */
[[nodiscard]] resource::Charge
subscriptionListCharge(std::size_t entryCount);

/**
 * @brief Parses an array of MPT issuance IDs from a JSON value.
 *
 * Extracts and returns a set of MPTID objects from the provided JSON array.
 *
 * @param jvArray The JSON value containing an array of MPT issuance IDs.
 * @return A HashSet containing the parsed MPTID objects.
 */
HardenedHashSet<MPTID>
parseMPTIssuanceIDs(json::Value const& jvArray);

/**
 * @brief Clamps a requested limit to the range a role may use.
 *
 * @param limit The requested limit.
 * @param range The allowed range for the limit value.
 * @param role The role of the requester; an unlimited role is not clamped.
 * @return The limit to use.
 */
[[nodiscard]] unsigned int
clampLimit(unsigned int limit, tuning::LimitRange const& range, Role const& role);

/**
 * @brief Retrieves the limit value from a JsonContext or sets a default.
 *
 * Reads the "limit" field from the given JsonContext, applies default, minimum,
 * and maximum constraints as appropriate, and returns an error as JSON if
 * validation fails.
 *
 * @param limit Reference to the variable where the limit value will be stored.
 * @param range The allowed range for the limit value.
 * @param context The JSON context from which to read the limit.
 * @return An optional JSON value containing an error if one occurred, or
 * std::nullopt on success.
 */
std::optional<json::Value>
readLimitField(unsigned int& limit, tuning::LimitRange const& range, JsonContext const& context);

/**
 * @brief Extracts a Seed from RPC parameters.
 *
 * Attempts to parse and return a Seed from the provided JSON RPC parameters.
 * If parsing fails, an error is set in the provided error JSON value.
 *
 * @param params The JSON value containing RPC parameters.
 * @param error Reference to a JSON value to be set with error information if
 * parsing fails.
 * @return An optional Seed if parsing is successful, or std::nullopt otherwise.
 */
std::optional<Seed>
getSeedFromRPC(json::Value const& params, json::Value& error);

/**
 * @brief Parses a XrplLib seed from RPC parameters.
 *
 * Attempts to extract and return a Seed from the provided JSON parameters using
 * XrplLib conventions.
 *
 * @param params The JSON value containing RPC parameters.
 * @return An optional Seed if parsing is successful, or std::nullopt otherwise.
 */
std::optional<Seed>
parseXrplLibSeed(json::Value const& params);

/**
 * @brief Chooses the ledger entry type based on RPC parameters.
 *
 * Determines the appropriate LedgerEntryType to use based on the provided JSON
 * parameters, and returns a pair containing the RPC status and the selected
 * type.
 *
 * @param params The JSON value containing RPC parameters.
 * @return A pair consisting of the RPC status and the chosen LedgerEntryType.
 */
std::pair<::rpc::Status, LedgerEntryType>
chooseLedgerEntryType(json::Value const& params);

/**
 * @brief Checks if the type is a valid filtering type for the account_objects
 * method.
 *
 * Determines whether the specified LedgerEntryType is valid for filtering in
 * the account_objects RPC method. Types such as Amendments, DirectoryNode,
 * FeeSettings, and LedgerHashes are not considered valid as they cannot be
 * owned by an account.
 *
 * @param type The ledger entry type to check.
 * @return true if the type is valid for account_objects filtering, false
 * otherwise.
 */
bool
isAccountObjectsValidType(LedgerEntryType const& type);

/**
 * @brief Generates a keypair for signature from RPC parameters.
 *
 * Attempts to derive a public and secret key pair from the provided JSON RPC
 * parameters. If an error occurs, it is set in the provided error JSON value.
 *
 * @param params The JSON value containing RPC parameters.
 * @param error Reference to a JSON value to be set with error information if
 * keypair generation fails.
 * @param apiVersion The API version to use for keypair derivation (defaults to
 * apiVersionIfUnspecified).
 * @return An optional pair containing the public and secret keys if successful,
 * or std::nullopt otherwise.
 */
std::optional<std::pair<PublicKey, SecretKey>>
keypairForSignature(
    json::Value const& params,
    json::Value& error,
    unsigned int apiVersion = kApiVersionIfUnspecified);

/**
 * Parse subscribe/unsubscribe parameters
 */
ErrorCodeI
parseSubUnsubJson(
    Asset& asset,
    json::Value const& jv,
    json::StaticString const& name,
    beast::Journal j);

}  // namespace rpc

}  // namespace xrpl
