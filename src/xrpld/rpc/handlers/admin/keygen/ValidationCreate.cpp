#include <xrpld/rpc/Context.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>

#include <optional>

namespace xrpl {

static std::optional<Seed>
validationSeed(json::Value const& params)
{
    if (!params.isMember(jss::secret))
        return randomSeed();

    return parseGenericSeed(params[jss::secret].asString());
}

// {
//   secret:   <string>  // optional
//   key_type: <string>  // optional: "secp256k1" (default), "dilithium" or "uov"
//                       // or "falcon"
//                       // or "shrincs"
//                       // or "sphincs"
// }
//
// This command requires Role::ADMIN access because it makes
// no sense to ask an untrusted server for this.
json::Value
doValidationCreate(rpc::JsonContext const& context)
{
    json::Value obj(json::ValueType::Object);

    auto seed = validationSeed(context.params);

    if (!seed)
        return rpcError(RpcBadSeed);

    // A validator key is secp256k1 unless the caller asks for dilithium or uov; an Ed25519 key
    // cannot sign validations, and [validator_key_type] defaults to secp256k1 for the returned
    // seed.
    KeyType keyType = KeyType::Secp256k1;
    if (context.params.isMember(jss::key_type))
    {
        if (!context.params[jss::key_type].isString())
            return rpc::expectedFieldError(jss::key_type, "string");
        auto const parsed = keyTypeFromString(context.params[jss::key_type].asString());
        if (parsed != KeyType::Secp256k1 && parsed != KeyType::Dilithium &&
            parsed != KeyType::UOV && parsed != KeyType::Falcon && parsed != KeyType::Shrincs &&
            parsed != KeyType::Sphincs)
            return rpcError(RpcBadKeyType);
        keyType = *parsed;
    }

    obj[jss::validation_seed] = toBase58(*seed);
    obj[jss::validation_key] = seedAs1751(*seed);
    obj[jss::key_type] = to_string(keyType);

    if (keyType == KeyType::UOV)
    {
        // A uov key is a validator's ephemeral key and has no Base58 form: the
        // public key is its validator reference, the private key its 32 byte
        // seed, and the key form is what its manifest carries.
        auto secret = pq::seedFromFamilySeed(*seed);
        auto const form =
            pq::publicKeyFromSeed(pq::KeyType::UovIp, Slice(secret.data(), secret.size()));
        if (!form)
        {
            secureErase(secret.data(), secret.size());
            return rpcError(RpcInternal);
        }
        obj[jss::validation_private_key] = strHex(secret);
        secureErase(secret.data(), secret.size());
        obj[jss::validation_public_key] = strHex(pq::makeValidatorReference(makeSlice(*form)));
        obj[jss::key_form] = strHex(*form);
        return obj;
    }

    // A SHRINCS key is a validator signing key, whose stateful tree has depth 0.
    auto const privateKey = generateValidatorSecretKey(keyType, *seed);

    obj[jss::validation_public_key] =
        toBase58(TokenType::NodePublic, derivePublicKey(keyType, privateKey));

    obj[jss::validation_private_key] = toBase58(TokenType::NodePrivate, privateKey);

    return obj;
}

}  // namespace xrpl
