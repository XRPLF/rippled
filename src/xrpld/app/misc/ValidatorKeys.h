#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

class Config;

/**
 * The [validator_key_type] of `config`, which also sets the node identity's key type: secp256k1
 * when the section is absent. The section is invalid when it is empty, names a type other than
 * secp256k1 or dilithium (an Ed25519 key cannot sign validations, proposals or handshakes), or
 * names two types that differ (the validators file's section is appended to the main file's).
 * The type falcon is valid too.
 * The type shrincs is valid too; the node identity is then secp256k1, and a [validation_seed]
 * gives a validator signing key (generateValidatorSecretKey).
 * The type sphincs is valid too; the node identity is then secp256k1.
 *
 * @param config The server's configuration.
 * @return The key type, or the error message that says why the section is invalid.
 */
[[nodiscard]] std::expected<KeyType, std::string>
configuredValidatorKeyType(Config const& config);

/**
 * Validator keys and manifest as set in configuration file.  Values will be
 * empty if not configured as a validator or not configured with a manifest.
 */
class ValidatorKeys
{
public:
    // Group all keys in a struct. Either all keys are valid or none are.
    struct Keys
    {
        PublicKey masterPublicKey;
        PublicKey publicKey;
        SecretKey secretKey;

        /**
         * The secret key expanded once from the 32 byte seed in `secretKey`
         * when `publicKey` is a uov validator reference; null otherwise.
         * Its bytes are erased when the last copy of the keys is destroyed.
         */
        std::shared_ptr<pq::ExpandedSecretKey const> uovSecretKey;

        Keys() = delete;
        Keys(PublicKey const& masterPublic, PublicKey const& pub, SecretKey secret)
            : masterPublicKey(masterPublic), publicKey(pub), secretKey(std::move(secret))
        {
        }

        /**
         * Sign a proposal's or a validation's signing hash with the
         * ephemeral key: a uov key with `uovSecretKey`, so its secret is not
         * expanded for each signature.
         *
         * @param digest The signing hash.
         * @return The signature.
         */
        [[nodiscard]] Buffer
        signDigest(UInt256 const& digest) const;
    };

    // Note: The existence of keys cannot be used as a proxy for checking the
    // validity of a configuration. It is possible to have a valid
    // configuration while not setting the keys, as per the constructor of
    // the ValidatorKeys class.
    std::optional<Keys> keys;
    NodeID nodeID;
    std::string manifest;
    std::uint32_t sequence = 0;

    ValidatorKeys() = delete;
    ValidatorKeys(Config const& config, beast::Journal j);

    [[nodiscard]] bool
    configInvalid() const
    {
        return configInvalid_;
    }

private:
    bool configInvalid_ = false;  //< Set to true if config was invalid
};

}  // namespace xrpl
