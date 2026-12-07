#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

class Config;

/**
 * The [validator_key_type] of `config`, which also sets the node identity's key type: secp256k1
 * when the section is absent. The section is invalid when it is empty, names a type other than
 * secp256k1, falcon or sphincs (an Ed25519 key cannot sign validations or proposals), or names
 * two types that differ (the validators file's section is appended to the main file's). A sphincs
 * validator's node identity is secp256k1: a SLH-DSA key does not sign handshakes.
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

        Keys() = delete;
        Keys(PublicKey const& masterPublic, PublicKey const& pub, SecretKey secret)
            : masterPublicKey(masterPublic), publicKey(pub), secretKey(std::move(secret))
        {
        }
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
