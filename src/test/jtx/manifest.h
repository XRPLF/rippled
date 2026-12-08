#pragma once

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

namespace xrpl::test::jtx {

// The network ID of the manifest tests. A network with an ID above 1024
// requires sfNetworkID in each transaction.
inline constexpr std::uint32_t kManifestTestNetworkID = 21'337;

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

/**
 * Build a manifest signed by `master` that names the key of `ephemeral`.
 *
 * A sequence of 0xFFFFFFFF makes it a revocation, which names no signing key
 * and carries no ephemeral signature.
 *
 * @param master The account whose key is the master key.
 * @param ephemeral The account whose key is the signing key.
 * @param seq The sequence of the manifest.
 * @param domain The domain of the manifest; an empty string sets no domain.
 * @return The serialized manifest.
 */
inline std::string
makeManifest(
    Account const& master,
    Account const& ephemeral,
    std::uint32_t seq,
    std::string const& domain = {})
{
    STObject st(sfGeneric);
    st[sfSequence] = seq;
    st[sfPublicKey] = master.pk();

    if (!domain.empty())
        st[sfDomain] = makeSlice(domain);

    if (seq != std::numeric_limits<std::uint32_t>::max())
    {
        st[sfSigningPubKey] = ephemeral.pk();
        auto const ephemeralType = publicKeyType(ephemeral.pk());
        if (!ephemeralType)
            Throw<std::runtime_error>("makeManifest: ephemeral key of unknown type");
        sign(st, HashPrefix::Manifest, *ephemeralType, ephemeral.sk());
    }

    auto const masterType = publicKeyType(master.pk());
    if (!masterType)
        Throw<std::runtime_error>("makeManifest: master key of unknown type");
    sign(st, HashPrefix::Manifest, *masterType, master.sk(), sfMasterSignature);

    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}

}  // namespace xrpl::test::jtx
