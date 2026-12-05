#include <xrpld/app/misc/ValidatorKeys.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>

namespace xrpl {

namespace {

// The validator reference of the uov key made from the 32 byte `seed`.
std::optional<PublicKey>
uovValidatorReference(SecretKey const& seed)
{
    auto const form = pq::publicKeyFromSeed(pq::KeyType::UovIp, Slice(seed.data(), seed.size()));
    if (!form)
        return std::nullopt;
    return PublicKey(makeSlice(pq::makeValidatorReference(makeSlice(*form))));
}

}  // namespace

Buffer
ValidatorKeys::Keys::signDigest(UInt256 const& digest) const
{
    if (!uovSecretKey)
        return xrpl::signDigest(publicKey, secretKey, digest);
    auto const sig = pq::sign(*uovSecretKey, Slice(digest.data(), digest.size()));
    if (!sig)
        logicError("ValidatorKeys::Keys::signDigest: uov signing failed");
    return Buffer{sig->data(), sig->size()};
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

    // A uov ephemeral key needs a manifest signed by its master key, so it
    // comes only in a [validator_token]; a [validation_seed] stays secp256k1.
    bool const uovEphemeral = config.exists(Sections::kValidatorEphemeralKeyType);
    if (uovEphemeral)
    {
        auto const& lines = config.section(Sections::kValidatorEphemeralKeyType).lines();
        if (lines.size() != 1 || lines.front() != to_string(KeyType::UOV))
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Invalid key type specified in ["
                            << Sections::kValidatorEphemeralKeyType << "]: it must be uov";
            return;
        }

        if (!config.exists(Sections::kValidatorToken))
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "[" << Sections::kValidatorEphemeralKeyType << "] uov needs a ["
                            << Sections::kValidatorToken << "]";
            return;
        }
    }

    if (config.exists(Sections::kValidatorToken))
    {
        // token is non-const so it can be moved from
        auto token = loadValidatorToken(config.section(Sections::kValidatorToken).lines());
        if (!token)
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Invalid token specified in [" << Sections::kValidatorToken << "]";
            return;
        }

        std::size_t const secretSize = uovEphemeral ? pq::kSeedBytes : SecretKey::kSize;
        if (token->validationSecret.size() != secretSize)
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "The secret in [" << Sections::kValidatorToken << "] is not a "
                            << to_string(uovEphemeral ? KeyType::UOV : KeyType::Secp256k1)
                            << " key";
            return;
        }

        auto const pk = uovEphemeral ? uovValidatorReference(token->validationSecret)
                                     : derivePublicKey(KeyType::Secp256k1, token->validationSecret);
        auto const m =
            deserializeManifest(base64Decode(token->manifest), EnabledAlgorithms::compiled());
        // The keys must be a pair that a manifest may carry once QuantumUOV is enabled: a uov
        // master key signs only for a uov signing key.
        if (!m || !pk || *pk != m->signingKey || !manifestKeysEnabled(*m, true))
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Invalid token specified in [" << Sections::kValidatorToken << "]";
            return;
        }

        // A uov secret is expanded once here, not for each signature.
        std::shared_ptr<pq::ExpandedSecretKey const> uovSecret;
        if (uovEphemeral)
        {
            uovSecret = pq::expandSecretKey(
                pq::KeyType::UovIp,
                Slice(token->validationSecret.data(), token->validationSecret.size()));
            if (!uovSecret)
            {
                configInvalid_ = true;
                JLOG(j.fatal()) << "The uov secret in [" << Sections::kValidatorToken
                                << "] does not expand";
                return;
            }
        }

        keys.emplace(m->masterKey, *pk, token->validationSecret);
        keys->uovSecretKey = std::move(uovSecret);
        nodeID = calcNodeID(m->masterKey);
        sequence = m->sequence;
        manifest = std::move(token->manifest);
    }
    else if (config.exists(Sections::kValidationSeed))
    {
        auto const seed =
            parseBase58<Seed>(config.section(Sections::kValidationSeed).lines().front());
        if (!seed)
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Invalid seed specified in [" << Sections::kValidationSeed << "]";
        }
        else
        {
            SecretKey const sk = generateSecretKey(KeyType::Secp256k1, *seed);
            PublicKey const pk = derivePublicKey(KeyType::Secp256k1, sk);
            keys.emplace(pk, pk, sk);
            nodeID = calcNodeID(pk);
            sequence = 0;
        }
    }
}
}  // namespace xrpl
