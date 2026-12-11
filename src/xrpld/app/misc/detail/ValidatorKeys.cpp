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
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/server/Manifest.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace xrpl {

namespace {

// The validator reference of the uov key made from the 32 byte `seed`.
std::optional<PublicKey>
uovValidatorReference(SecretKey const& seed)
{
    auto const form =
        uov::publicKeyFromSeed(uov::ParameterSet::UovIp, Slice(seed.data(), seed.size()));
    // The seed has 32 bytes and the type is UovIp, so the key generation of
    // pqov does not fail.
    if (!form)
        return std::nullopt;  // LCOV_EXCL_LINE
    return validatorReferenceKey(makeSlice(*form));
}

}  // namespace

Buffer
ValidatorKeys::Keys::signDigest(UInt256 const& digest) const
{
    if (!uovSecretKey)
        return xrpl::signDigest(publicKey, secretKey, digest);
    auto const sig = uov::sign(*uovSecretKey, Slice(digest.data(), digest.size()));
    if (!sig)
        Throw<std::runtime_error>("uov signing failed");  // LCOV_EXCL_LINE pqov failure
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

        auto const m = deserializeManifest(base64Decode(token->manifest));
        // The manifest names the signing key: with a uov key, the token's secret is its seed.
        bool const uovEphemeral = m && m->signingKeyForm;
        auto const pk = uovEphemeral ? uovValidatorReference(token->validationSecret)
                                     : derivePublicKey(KeyType::Secp256k1, token->validationSecret);
        // The keys must be a pair that a manifest may carry once QuantumUOV is enabled: a uov
        // master key signs only for a uov signing key.
        if (!m || !pk || *pk != m->signingKey || !validatorKeysEnabled(*m, true))
        {
            configInvalid_ = true;
            JLOG(j.fatal()) << "Invalid token specified in [" << Sections::kValidatorToken << "]";
            return;
        }

        // A uov secret is expanded once here, not for each signature.
        std::shared_ptr<uov::ExpandedSecretKey const> uovSecret;
        if (uovEphemeral)
        {
            uovSecret = uov::expandSecretKey(
                uov::ParameterSet::UovIp,
                Slice(token->validationSecret.data(), token->validationSecret.size()));
            if (!uovSecret)
            {
                // LCOV_EXCL_START pqov failure: the same seed gave the public key above
                configInvalid_ = true;
                JLOG(j.fatal()) << "The uov secret in [" << Sections::kValidatorToken
                                << "] does not expand";
                return;
                // LCOV_EXCL_STOP
            }
        }

        keys.emplace(m->masterKey, *pk, token->validationSecret, std::move(uovSecret));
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
