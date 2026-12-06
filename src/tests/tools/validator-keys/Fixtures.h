#pragma once

#include <tools/validator-keys/Error.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/server/Manifest.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

// Messages of the tool that more than one test file expects.
inline constexpr std::string_view kBadManifest = "Manifest is not properly signed";
inline constexpr std::string_view kRevoked = "Validator keys have been revoked.";
inline constexpr std::string_view kExhausted =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";
inline constexpr std::string_view kNoSecret = "This key file cannot be used to sign.";
inline constexpr std::string_view kDomainFormat =
    "The domain field must use the '[host.][subdomain.]domain.tld' format";
inline constexpr std::string_view kOlderManifest =
    "The list to append to holds a blob under an older manifest; sign its lists again with "
    "this token, without --append";
inline constexpr std::string_view kExpiredList =
    R"(The list's "expiration" is not after now; a server would take it as expired)";

/**
 * Runs an action and gives the message of the error it returns.
 *
 * @tparam Action A callable without parameters that returns an `Expected`.
 * @param action The action to run.
 * @return The message of the error that @p action returns, or an empty
 *         string when it returns a value.
 */
template <std::invocable Action>
    requires requires(std::invoke_result_t<Action> result) { result.error().message; }
[[nodiscard]] std::string
errorOf(Action&& action)
{
    auto const result = std::invoke(std::forward<Action>(action));
    return result ? std::string() : result.error().message;
}

/**
 * Tells whether a report of `verify_list` holds an error.
 *
 * @param report The report, as `verifyList` returns it.
 * @param error The text of the error.
 * @return true if the "errors" of @p report hold @p error.
 */
[[nodiscard]] bool
reportsError(json::Value const& report, std::string_view error);

/**
 * Builds the message the tool gives when the system refuses a file.
 *
 * The message is `<what>: <file>: <the system's text for errorCode>`.
 *
 * @param what What the tool did with the file, as the message starts.
 * @param file The file the message names.
 * @param errorCode An errno value.
 * @return The message.
 */
[[nodiscard]] std::string
fileError(std::string_view what, std::filesystem::path const& file, int errorCode);

/**
 * Writes text to a file.
 *
 * @param file The file to write.
 * @param text The contents the file gets.
 *
 * @throws std::runtime_error if the file cannot be written.
 */
void
writeFile(std::filesystem::path const& file, std::string const& text);

/**
 * Takes the value a test relies on being present.
 *
 * An empty optional fails the test with an exception at the line that
 * expected the value.
 *
 * @tparam T The type of the value.
 * @param value The optional that must hold a value.
 * @return The value that @p value holds.
 *
 * @throws std::runtime_error if @p value is empty.
 */
template <class T>
[[nodiscard]] T
required(std::optional<T> value)
{
    if (!value)
        Throw<std::runtime_error>("required value is missing");
    return std::move(*value);
}

/**
 * Takes the value a test relies on a function of the tool to return.
 *
 * An error fails the test with an exception that carries the error's message.
 *
 * @tparam T The type of the value.
 * @param value The result that must hold a value.
 * @return The value that @p value holds.
 *
 * @throws std::runtime_error if @p value holds an error.
 */
template <class T>
    requires(!std::is_void_v<T>)
[[nodiscard]] T
required(Expected<T> value)
{
    if (!value)
        Throw<std::runtime_error>(value.error().message);
    return std::move(*value);
}

/**
 * Checks that a step a test relies on did not fail.
 *
 * An error fails the test with an exception that carries the error's message.
 *
 * @param value The result that must hold no error.
 *
 * @throws std::runtime_error if @p value holds an error.
 */
inline void
required(Expected<void> const& value)
{
    if (!value)
        Throw<std::runtime_error>(value.error().message);
}

/**
 * Signs bytes with a signing key.
 *
 * `sign_list` does the same with a token's signing key, and a hardware signer
 * does the same with the bytes a command prints.
 *
 * @param bytes The bytes to sign.
 * @param signingKey The public key of the signing key.
 * @param signingSecret The secret key of the signing key.
 * @return The signature as hex.
 */
[[nodiscard]] std::string
signatureHex(Slice bytes, PublicKey const& signingKey, SecretKey const& signingSecret);

/**
 * Builds a manifest signed with both secrets.
 *
 * The tests build forged and rotated manifests with it.
 *
 * @param masterKey The master public key the manifest names.
 * @param masterSecret The secret that makes the master signature.
 * @param signingKey The signing public key the manifest names.
 * @param signingSecret The secret that makes the signing key's signature.
 * @param sequence The manifest's sequence.
 * @return The manifest, serialized.
 */
[[nodiscard]] std::string
makeManifest(
    PublicKey const& masterKey,
    SecretKey const& masterSecret,
    PublicKey const& signingKey,
    SecretKey const& signingSecret,
    std::uint32_t sequence);

/**
 * Makes validators, each with a new ed25519 master key.
 *
 * @param count The number of validators.
 * @return One secp256k1 token for each validator, with its manifest.
 */
[[nodiscard]] std::vector<ValidatorToken>
makeValidators(std::size_t count);

/**
 * Builds the unsigned list text a publisher's prepare step writes.
 *
 * The list holds one validator per token, each with its manifest.
 *
 * @param validators The tokens of the validators the list names.
 * @param sequence The list's sequence.
 * @param expiration The list's expiration time.
 * @param effective The list's effective time; the list has no "effective"
 *                  field when this is empty.
 * @return The list as JSON text.
 */
[[nodiscard]] std::string
unsignedListText(
    std::vector<ValidatorToken> const& validators,
    std::uint32_t sequence,
    std::uint32_t expiration,
    std::optional<std::uint32_t> effective = std::nullopt);

}  // namespace xrpl::tools::test
