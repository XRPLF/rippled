#include <Fixtures.h>

#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/server/Manifest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace xrpl::tools::test {

bool
reportsError(json::Value const& report, std::string_view error)
{
    return std::ranges::any_of(report["errors"], [&](json::Value const& reported) {
        return reported.asString() == error;
    });
}

std::string
fileError(std::string_view what, std::filesystem::path const& file, int errorCode)
{
    return std::format(
        "{}: {}: {}", what, file.string(), std::generic_category().message(errorCode));
}

void
writeFile(std::filesystem::path const& file, std::string const& text)
{
    std::error_code writeError;
    writeFileContents(writeError, file, text);
    if (writeError)
    {
        Throw<std::runtime_error>(
            std::format("Cannot write {}: {}", file.string(), writeError.message()));
    }
}

std::string
signatureHex(Slice bytes, PublicKey const& signingKey, SecretKey const& signingSecret)
{
    return strHex(sign(signingKey, signingSecret, bytes));
}

std::string
makeManifest(
    PublicKey const& masterKey,
    SecretKey const& masterSecret,
    PublicKey const& signingKey,
    SecretKey const& signingSecret,
    std::uint32_t sequence)
{
    STObject manifest(sfGeneric);
    manifest[sfSequence] = sequence;
    manifest[sfPublicKey] = masterKey;
    manifest[sfSigningPubKey] = signingKey;
    xrpl::sign(manifest, HashPrefix::Manifest, required(publicKeyType(signingKey)), signingSecret);
    xrpl::sign(
        manifest,
        HashPrefix::Manifest,
        required(publicKeyType(masterKey)),
        masterSecret,
        sfMasterSignature);
    Serializer serializer;
    manifest.add(serializer);
    return std::string(static_cast<char const*>(serializer.data()), serializer.size());
}

std::vector<ValidatorToken>
makeValidators(std::size_t count)
{
    std::vector<ValidatorToken> validators;
    validators.reserve(count);
    while (validators.size() < count)
    {
        SigningKeys keys(KeyType::Ed25519);
        validators.push_back(required(keys.createToken(KeyType::Secp256k1)));
    }
    return validators;
}

std::string
unsignedListText(
    std::vector<ValidatorToken> const& validators,
    std::uint32_t sequence,
    std::uint32_t expiration,
    std::optional<std::uint32_t> effective)
{
    std::string entries;
    std::string_view separator = "\n";
    for (auto const& validator : validators)
    {
        auto const manifest = required(deserializeManifest(base64Decode(validator.manifest)));
        std::format_to(
            std::back_inserter(entries),
            R"({}    {{"validation_public_key": "{}", "manifest": "{}"}})",
            separator,
            strHex(manifest.masterKey),
            validator.manifest);
        separator = ",\n";
    }
    return std::format(
        "{{\n  \"sequence\": {}{},\n  \"expiration\": {},\n  \"validators\": [{}\n  ]\n}}\n",
        sequence,
        effective ? std::format(",\n  \"effective\": {}", *effective) : "",
        expiration,
        entries);
}

}  // namespace xrpl::tools::test
