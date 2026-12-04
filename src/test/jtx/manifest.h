#pragma once

#include <test/jtx/Env.h>

#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/jss.h>

#include <string>

namespace xrpl::test::jtx {

/**
 * Submit a manifest through the `manifest` parameter of the submit RPC.
 *
 * The server builds the unsigned SetManifest transaction for the manifest,
 * with its canonical Fee, and submits it (OnChainManifests).
 *
 * @param env The environment.
 * @param manifest The serialized manifest.
 * @return The result object of the RPC.
 */
inline json::Value
submitManifest(Env& env, std::string const& manifest)
{
    json::Value params;
    params[jss::manifest] = strHex(manifest);
    return env.rpc("json", "submit", to_string(params))[jss::result];
}

}  // namespace xrpl::test::jtx
