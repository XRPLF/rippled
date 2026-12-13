#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl::test::jtx {

/**
 * A uov validator signing key: its 32 byte seed, key form and validator
 * reference.
 */
struct UOVValidatorKey
{
    SecretKey seed;
    Blob keyForm;
    PublicKey reference;
};

/**
 * The key form of the uov key of a 32 byte seed.
 *
 * @param seed The seed.
 * @return The key form.
 * @throws std::runtime_error when `seed` is not 32 bytes.
 */
inline Blob
uovKeyForm(Slice const& seed)
{
    auto form = pq::publicKeyFromSeed(pq::KeyType::UovIp, seed);
    if (!form)
        Throw<std::runtime_error>("uovKeyForm: no key form");
    return std::move(*form);
}

/**
 * Make the uov key of a 32 byte seed.
 *
 * @param seed The seed.
 * @return The key.
 */
inline UOVValidatorKey
uovValidatorKey(SecretKey const& seed)
{
    auto form = uovKeyForm(Slice(seed.data(), seed.size()));
    PublicKey const reference(makeSlice(pq::makeValidatorReference(makeSlice(form))));
    return {.seed = seed, .keyForm = std::move(form), .reference = reference};
}

/**
 * Make a uov validator signing key from a random seed; any 32 bytes are one.
 *
 * @return The key.
 */
inline UOVValidatorKey
randomUOVValidatorKey()
{
    return uovValidatorKey(randomSecretKey());
}

/**
 * Sign `data` with the uov key of a 32 byte seed.
 *
 * @param seed The seed.
 * @param data The signed bytes.
 * @return The signature.
 * @throws std::runtime_error when `seed` is not 32 bytes.
 */
inline Blob
uovSign(Slice const& seed, Slice const& data)
{
    auto sig = pq::sign(pq::KeyType::UovIp, seed, data);
    if (!sig)
        Throw<std::runtime_error>("uovSign: uov signing failed");
    return std::move(*sig);
}

/**
 * Sign `data` with a uov key.
 *
 * @param key The key.
 * @param data The signed bytes.
 * @return The signature.
 */
inline Blob
uovSign(UOVValidatorKey const& key, Slice const& data)
{
    return uovSign(Slice(key.seed.data(), key.seed.size()), data);
}

/**
 * Serialize a manifest of `master` whose signing key is `signing`, signed by
 * both keys.
 *
 * @param master The master key pair, of any type.
 * @param signing The uov signing key.
 * @param sequence The manifest sequence.
 * @return The serialized manifest.
 */
inline std::string
uovValidatorManifest(
    std::pair<PublicKey, SecretKey> const& master,
    UOVValidatorKey const& signing,
    std::uint32_t sequence)
{
    auto const masterType = publicKeyType(master.first);
    if (!masterType)
        Throw<std::invalid_argument>("uovValidatorManifest: unknown master key type");

    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = master.first;
    st[sfSigningPubKey] = makeSlice(signing.keyForm);

    Serializer data;
    data.add32(HashPrefix::Manifest);
    st.addWithoutSigningFields(data);
    st[sfSignature] = makeSlice(uovSign(signing, data.slice()));

    sign(st, HashPrefix::Manifest, *masterType, master.second, sfMasterSignature);

    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}

/**
 * Serialize a manifest whose master key is the uov key `master`, as a
 * validator-list publisher's is, signed by both keys.
 *
 * @param master The uov master key.
 * @param signing The signing key: a uov key, or a key pair of any other type.
 * @param sequence The manifest sequence.
 * @return The serialized manifest.
 */
/** @{ */
inline std::string
uovMasterManifest(
    UOVValidatorKey const& master,
    UOVValidatorKey const& signing,
    std::uint32_t sequence)
{
    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = makeSlice(master.keyForm);
    st[sfSigningPubKey] = makeSlice(signing.keyForm);

    Serializer data;
    data.add32(HashPrefix::Manifest);
    st.addWithoutSigningFields(data);
    st[sfSignature] = makeSlice(uovSign(signing, data.slice()));
    st[sfMasterSignature] = makeSlice(uovSign(master, data.slice()));

    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}

inline std::string
uovMasterManifest(
    UOVValidatorKey const& master,
    std::pair<PublicKey, SecretKey> const& signing,
    std::uint32_t sequence)
{
    auto const signingType = publicKeyType(signing.first);
    if (!signingType)
        Throw<std::invalid_argument>("uovMasterManifest: unknown signing key type");

    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = makeSlice(master.keyForm);
    st[sfSigningPubKey] = signing.first;
    sign(st, HashPrefix::Manifest, *signingType, signing.second);

    Serializer data;
    data.add32(HashPrefix::Manifest);
    st.addWithoutSigningFields(data);
    st[sfMasterSignature] = makeSlice(uovSign(master, data.slice()));

    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}
/** @} */

/**
 * Serialize the revocation of the uov master key `master`: the largest
 * sequence, no signing key, signed by the master key.
 *
 * @param master The uov master key.
 * @return The serialized manifest.
 */
inline std::string
uovMasterRevocation(UOVValidatorKey const& master)
{
    STObject st(sfGeneric);
    st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
    st[sfPublicKey] = makeSlice(master.keyForm);

    Serializer data;
    data.add32(HashPrefix::Manifest);
    st.addWithoutSigningFields(data);
    st[sfMasterSignature] = makeSlice(uovSign(master, data.slice()));

    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}

}  // namespace xrpl::test::jtx
