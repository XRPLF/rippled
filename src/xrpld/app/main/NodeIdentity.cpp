#include <xrpld/app/main/NodeIdentity.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorKeys.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/contract.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/server/Wallet.h>

#include <boost/program_options/variables_map.hpp>

#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl {

std::pair<PublicKey, SecretKey>
getNodeIdentity(Application& app, boost::program_options::variables_map const& cmdline)
{
    std::optional<Seed> seed;

    if (cmdline.contains("nodeid"))
    {
        seed = parseGenericSeed(cmdline["nodeid"].as<std::string>(), false);

        if (!seed)
            Throw<std::runtime_error>("Invalid 'nodeid' in command line");
    }
    else if (app.config().exists(Sections::kNodeSeed))
    {
        seed = parseBase58<Seed>(app.config().section(Sections::kNodeSeed).lines().front());

        if (!seed)
        {
            Throw<std::runtime_error>(
                std::format("Invalid [{}] in configuration file", Sections::kNodeSeed));
        }
    }

    auto const nodeKeyType = [&app, &seed] {
        // [node_key_type] sets the node identity's key type, whatever [validator_key_type] says.
        if (app.config().exists(Sections::kNodeKeyType))
        {
            auto const& lines = app.config().section(Sections::kNodeKeyType).lines();
            auto const type = lines.empty() ? std::nullopt : keyTypeFromString(lines.front());
            if (!type || (*type != KeyType::Secp256k1 && *type != KeyType::Falcon))
            {
                Throw<std::runtime_error>(std::format(
                    "Invalid key type specified in [{}]: it must be secp256k1 or falcon",
                    Sections::kNodeKeyType));
            }
            // The wallet database returns the pair it stores, of any type, so a Falcon node
            // identity needs a seed.
            if (*type == KeyType::Falcon && !seed)
            {
                Throw<std::runtime_error>(std::format(
                    "[{}] falcon needs [{}] or --nodeid",
                    Sections::kNodeKeyType,
                    Sections::kNodeSeed));
            }
            return *type;
        }

        auto const keyType = configuredValidatorKeyType(app.config());
        if (!keyType)
            Throw<std::runtime_error>(keyType.error());

        // A node signs a handshake for each peer connection. A stateless SHRINCS signature takes
        // about 0.1 to 0.5 seconds and a SLH-DSA signature about half a second, so a SHRINCS or
        // SLH-DSA validator keeps a secp256k1 node identity.
        return *keyType == KeyType::Shrincs || *keyType == KeyType::Sphincs ? KeyType::Secp256k1
                                                                            : *keyType;
    }();

    if (seed)
    {
        auto const secretKey = generateSecretKey(nodeKeyType, *seed);
        auto const publicKey = derivePublicKey(nodeKeyType, secretKey);

        return {publicKey, secretKey};
    }

    auto db = app.getWalletDB().checkoutDb();

    if (cmdline.contains("newnodeid"))
        clearNodeIdentity(*db);

    return getNodeIdentity(*db, nodeKeyType);
}

}  // namespace xrpl
