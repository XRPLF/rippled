#pragma once

#include <tools/validator-keys/Commands.h>
#include <tools/validator-keys/ListSigning.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

/**
 * What one command run produced.
 */
struct Run
{
    int rc;
    std::string out;
    std::string err;
};

/**
 * What a test enters when a command asks for a signature: given the bytes the
 * command printed, as hex, it returns the line for the command's stdin.
 */
using Answer = std::function<std::string(std::string const& bytesHex)>;

/**
 * The answer of whoever holds the master key of @p holder: its signature of
 * the bytes, as hex. @p holder must outlive the answer.
 */
Answer
signedBy(SigningKeys const& holder);

/**
 * Runs a command in this process.
 *
 * @param answers One for each signature the command asks for, in order; a
 *        command that asks for more gets an empty line
 */
Run
run(std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::vector<Answer> const& answers = {});

/**
 * The message of the std::runtime_error @p f throws, or an empty string.
 */
std::string
errorOf(std::function<void()> const& f);

ToolOptions
optionsFor(std::filesystem::path const& keyFile);

/**
 * Writes @p text to @p file.
 *
 * @throws std::runtime_error if the file cannot be written
 */
void
writeFile(std::filesystem::path const& file, std::string const& text);

std::string
readFile(std::filesystem::path const& file);

/**
 * The value a test relies on being present; an empty optional fails the test
 * with an exception at the line that expected it.
 */
template <class T>
T
required(std::optional<T> value)
{
    if (!value)
        throw std::runtime_error("required value is missing");
    return std::move(*value);
}

/**
 * Signs hex-encoded bytes with the master key of @p holder, as a hardware
 * signer does with the bytes a command prints.
 *
 * @return The signature as hex
 */
std::string
signHex(SigningKeys const& holder, std::string const& hex);

/**
 * A signer that signs with the master key of @p holder: the test's stand-in
 * for a key held outside the tool. @p holder must outlive the signer.
 */
Signer
signerOf(SigningKeys const& holder);

/**
 * Signs a list's bytes, as `sign_list` does with a token's signing key.
 *
 * @return The signature as hex
 */
std::string
signList(UnsignedList const& list, PublicKey const& signingKey, SecretKey const& signingSecret);

/**
 * Returns a manifest signed with both secrets, serialized. The tests build
 * forged and rotated manifests with it.
 */
std::string
makeManifest(
    PublicKey const& masterKey,
    SecretKey const& masterSecret,
    PublicKey const& signingKey,
    SecretKey const& signingSecret,
    std::uint32_t sequence);

/**
 * Returns a revocation of @p masterKey signed with @p masterSecret, serialized.
 */
std::string
makeRevocation(PublicKey const& masterKey, SecretKey const& masterSecret);

/**
 * A publisher: master keys and the token carrying its ed25519 signing key.
 */
struct Publisher
{
    SigningKeys keys{KeyType::Ed25519};
    ValidatorToken token;
    Manifest manifest;
    PublicKey signingKey;

    Publisher();
};

std::vector<ValidatorToken>
makeValidators(std::size_t count);

/**
 * The unsigned list text a publisher's prepare step writes: one validator per
 * token, each with its manifest.
 */
std::string
unsignedListText(
    std::vector<ValidatorToken> const& validators,
    std::uint32_t sequence,
    std::uint32_t expiration,
    std::optional<std::uint32_t> effective = std::nullopt);

}  // namespace xrpl::tools::test
