#include <xrpld/app/misc/ValidatorKeys.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base64.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/server/Manifest.h>

#include <algorithm>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl {

std::expected<KeyType, std::string>
configuredValidatorKeyType(Config const& config)
{
    if (!config.exists(Sections::kValidatorKeyType))
        return KeyType::Secp256k1;

    auto const invalid = [](std::string const& reason) {
        return std::unexpected(
            std::string("Invalid key type specified in [") + Sections::kValidatorKeyType +
            "]: " + reason);
    };

    auto const& lines = config.section(Sections::kValidatorKeyType).lines();
    auto const type = lines.empty() ? std::nullopt : keyTypeFromString(lines.front());
    if (!type || (*type != KeyType::Secp256k1 && *type != KeyType::Dilithium))
        return invalid("it must be secp256k1 or dilithium");
    if (std::ranges::any_of(
            lines, [&type](std::string const& line) { return keyTypeFromString(line) != type; }))
    {
        return invalid(
            "it names more than one key type (the validators file's section is added to the "
            "main file's)");
    }
    return *type;
}

ValidatorKeys::ValidatorKeys(Config const& config, beast::Journal j)
{
    if (config.exists(Sections::kValidatorToken) && config.exists(Sections::kValidationSeed))
    {
        configInvalid_ = true;
        JLOG(j.fatal()) << "Cannot specify both [" << Sections::kValidationSeed << "] and ["
                        << Sections::kValidatorToken << "]";
        return;
    }

    if (!config.exists(Sections::kValidatorToken) && !config.exists(Sections::kValidationSeed))
        return;

    auto const keyType = configuredValidatorKeyType(config);
    if (!keyType)
    {
        configInvalid_ = true;
        JLOG(j.fatal()) << keyType.error();
        return;
    }

    if (config.exists(Sections::kValidatorToken))
    {
        // token is non-const so it can be moved from
        auto token = loadValidatorToken(config.section(Sections::kValidatorToken).lines());
        if (!token)
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Could not load token specified in [" << Sections::kValidatorToken
                            << "]";
            return;
        }

        auto const secretSize =
            *keyType == KeyType::Dilithium ? SecretKey::kDilithiumSize : SecretKey::kSize;
        if (token->validationSecret.size() != secretSize)
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "The secret in [" << Sections::kValidatorToken << "] is not a "
                            << to_string(*keyType) << " key";
            return;
        }

        auto const pk = [type = *keyType,
                         &secret = token->validationSecret]() -> std::optional<PublicKey> {
            try
            {
                return derivePublicKey(type, secret);
            }
            catch (std::invalid_argument const&)
            {
                return std::nullopt;
            }
        }();
        auto const m = deserializeManifest(base64Decode(token->manifest));
        if (!pk || !m || *pk != m->signingKey)
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Invalid token specified in [" << Sections::kValidatorToken << "]";
            return;
        }

        keys.emplace(m->masterKey, *pk, token->validationSecret);
        nodeID = calcNodeID(m->masterKey);
        sequence = m->sequence;
        manifest = std::move(token->manifest);
        return;
    }

    auto const seed = parseBase58<Seed>(config.section(Sections::kValidationSeed).lines().front());
    if (!seed)
    {
        configInvalid_ = true;
        JLOG(j.fatal()) << "Invalid seed specified in [" << Sections::kValidationSeed << "]";
        return;
    }

    SecretKey const sk = generateSecretKey(*keyType, *seed);
    PublicKey const pk = derivePublicKey(*keyType, sk);
    keys.emplace(pk, pk, sk);
    nodeID = calcNodeID(pk);
    sequence = 0;
}
}  // namespace xrpl
