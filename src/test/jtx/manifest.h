#pragma once

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>

#include <cstdint>
#include <limits>
#include <memory>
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
 * Fund the account of a master key, which pays for its manifest.
 *
 * No key signs for the account of a uov master key's reference, so the
 * account is funded by a payment and sets no flags.
 *
 * @param env The environment.
 * @param masterKey The master key.
 * @param name The name of the account.
 * @return The account.
 */
inline Account
fundMasterAccount(Env& env, PublicKey const& masterKey, std::string const& name = "master")
{
    Account const account{name, calcAccountID(masterKey)};
    env.fund(XRP(1'000), noripple(account));
    env.close();
    return account;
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

/**
 * Build a ledger entry that holds `manifest`, as SetManifest writes one.
 *
 * @param kl The keylet of the entry.
 * @param account The account that pays for the manifest.
 * @param manifest The serialized manifest; it must parse.
 * @return The entry.
 */
inline std::shared_ptr<SLE>
manifestLedgerEntry(Keylet const& kl, AccountID const& account, std::string const& manifest)
{
    auto const parsed = deserializeManifest(manifest);
    if (!parsed)
        Throw<std::runtime_error>("manifestLedgerEntry: the manifest does not parse");
    SerialIter sit{makeSlice(manifest)};
    STObject const fields{sit, sfGeneric};
    auto sle = std::make_shared<SLE>(kl);
    sle->setAccountID(sfAccount, account);
    sle->setFieldU32(sfSequence, parsed->sequence);
    sle->setFieldVL(sfPublicKey, parsed->masterKey.slice());
    if (parsed->signingKey)
        sle->setFieldVL(sfSigningPubKey, parsed->signingKey->slice());
    if (parsed->masterKeyForm)
        sle->at(sfMasterKeyForm) = fields.at(sfPublicKey);
    if (parsed->signingKeyForm)
        sle->at(sfSigningKeyForm) = fields.at(sfSigningPubKey);
    sle->at(~sfDomain) = fields.at(~sfDomain);
    sle->at(sfMasterSignature) = fields.at(sfMasterSignature);
    sle->at(~sfSignature) = fields.at(~sfSignature);
    sle->setFieldU64(sfOwnerNode, 0);
    sle->setFieldH256(sfPreviousTxnID, uint256{});
    sle->setFieldU32(sfPreviousTxnLgrSeq, 0);
    return sle;
}

/**
 * Change one bit of the master signature of a manifest.
 *
 * @param manifest The serialized manifest.
 * @return The manifest, which parses and does not verify.
 */
inline std::string
forgeMasterSignature(std::string const& manifest)
{
    SerialIter sit{makeSlice(manifest)};
    STObject st{sit, sfGeneric};
    auto signature = st.getFieldVL(sfMasterSignature);
    signature[signature.size() / 2] ^= 0xff;
    st.setFieldVL(sfMasterSignature, signature);
    Serializer s;
    st.add(s);
    return std::string{static_cast<char const*>(s.data()), s.size()};
}

}  // namespace xrpl::test::jtx
