#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace xrpl {

class Config;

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
        std::shared_ptr<uov::ExpandedSecretKey const> uovSecretKey;

        Keys() = delete;
        Keys(
            PublicKey const& masterPublic,
            PublicKey const& pub,
            SecretKey const& secret,
            std::shared_ptr<uov::ExpandedSecretKey const> uovSecret = {})
            : masterPublicKey(masterPublic)
            , publicKey(pub)
            , secretKey(secret)
            , uovSecretKey(std::move(uovSecret))
        {
        }

        /**
         * Sign a proposal's or a validation's signing hash with the
         * ephemeral key: a uov key with `uovSecretKey`, so its secret is not
         * expanded for each signature.
         *
         * @param digest The signing hash.
         * @return The signature.
         * @throws std::runtime_error when the uov signature cannot be made
         *     for this digest.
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
