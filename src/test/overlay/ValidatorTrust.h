#pragma once

#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/contract.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/NetworkOPs.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace xrpl::test {

/**
 * The config of a server on a network whose id requires sfNetworkID, as an
 * unsigned SetManifest does.
 */
inline std::unique_ptr<Config>
manifestConfig()
{
    return jtx::envconfig([](std::unique_ptr<Config> cfg) {
        cfg = jtx::networkID(std::move(cfg), jtx::kManifestTestNetworkID);
        // The amount jtx::fundMasterAccount gives pays for three uov manifests at this fee
        // only.
        cfg->fees.referenceFee = 10;
        return cfg;
    });
}

/**
 * The config of a server in network mode. Such a server validates a ledger
 * only with a quorum of validations. It is private and has one local address
 * to start from, so it connects to no peer and looks up no name.
 *
 * @param databases The directory of the databases of the server.
 * @param validator The master key that the server lists in [validators].
 */
inline std::unique_ptr<Config>
networkModeConfig(TempDir const& databases, PublicKey const& validator)
{
    auto config = manifestConfig();
    config->setupControl(true, true, false);
    config->legacy("database_path", databases.path());
    config->section(Sections::kValidators).append(toBase58(TokenType::NodePublic, validator));
    config->peerPrivate = true;
    config->ips = {"127.0.0.1 51235"};
    return config;
}

/**
 * Trust the validator of `masterKey`, without a ledger close, so no close
 * reads its manifest.
 *
 * @param env The server.
 * @param masterKey The master key of the validator.
 * @throws std::runtime_error When the key does not load.
 */
inline void
trustValidator(jtx::Env& env, PublicKey const& masterKey)
{
    auto& validators = env.app().getValidators();
    if (!validators.load(std::nullopt, {toNodePublicText(masterKey)}, {}))
        Throw<std::runtime_error>("trustValidator: the validator key does not load");
    std::ignore = validators.updateTrusted(
        {},
        env.timeKeeper().now(),
        env.app().getOPs(),
        env.app().getOverlay(),
        env.app().getHashRouter(),
        true);
}

}  // namespace xrpl::test
