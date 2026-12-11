#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/digest.h>

#include <tests/libxrpl/helpers/UOVVectors.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace xrpl::test::jtx {

/**
 * A uov key: its 32 byte seed, its key form, the validator reference and the
 * key id of the key form, and the secret key expanded once for uovSign().
 */
struct UOVValidatorKey
{
    SecretKey seed;
    Blob keyForm;
    PublicKey reference;
    AccountID keyID;
    std::shared_ptr<uov::ExpandedSecretKey const> secret;
};

/**
 * A key form as the manifest code shares it: the bytes with their owner.
 *
 * @param keyForm The key form.
 * @return A view of a copy of `keyForm` that the pointer keeps alive.
 */
inline uov::SharedKeyForm
sharedKeyForm(Blob keyForm)
{
    struct Held
    {
        Blob bytes;
        Slice form;
    };
    auto const held = std::make_shared<Held>();
    held->bytes = std::move(keyForm);
    held->form = makeSlice(held->bytes);
    return {held, &held->form};
}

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
    auto form = uov::publicKeyFromSeed(uov::ParameterSet::UovIp, seed);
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
    Slice const seedBytes(seed.data(), seed.size());
    auto form = uovKeyForm(seedBytes);
    PublicKey const reference(makeSlice(uov::makeValidatorReference(makeSlice(form))));
    auto const keyID = uov::calcKeyID(makeSlice(form));
    auto secret = uov::expandSecretKey(uov::ParameterSet::UovIp, seedBytes);
    if (!secret)
        Throw<std::runtime_error>("uovValidatorKey: no expanded secret key");
    return {
        .seed = seed,
        .keyForm = std::move(form),
        .reference = reference,
        .keyID = keyID,
        .secret = std::move(secret),
    };
}

/**
 * Make the uov key of a vector seed and compare it with the vector.
 *
 * @param seedHex The 32 byte seed, as hex.
 * @param keyIDHex The key id of the vector, as hex.
 * @param referenceHex The validator reference of the vector, as hex.
 * @return The key, with the key id and the reference of the vector.
 * @throws std::runtime_error when the key id or the validator reference of
 *     the made key form is not the vector's.
 */
inline UOVValidatorKey
uovKeyOfVector(std::string_view seedHex, std::string_view keyIDHex, std::string_view referenceHex)
{
    auto const seed = strUnHex(seedHex);
    auto const reference = strUnHex(referenceHex);
    AccountID keyID;
    if (!seed || !reference || !keyID.parseHex(keyIDHex))
        Throw<std::runtime_error>("uovKeyOfVector: not hex");
    auto key = uovValidatorKey(SecretKey{makeSlice(*seed)});
    if (key.keyID != keyID || key.reference != PublicKey{makeSlice(*reference)})
        Throw<std::runtime_error>("uovKeyOfVector: the key differs from its vector");
    return key;
}

/**
 * The key of `kVectors[i]`, made once for the process.
 *
 * @param i The index of the vector: 0, 1 or 2.
 * @return The key.
 * @throws std::runtime_error when the made key differs from the vector.
 */
inline UOVValidatorKey const&
uovVectorKey(std::size_t i)
{
    static std::array<UOVValidatorKey, 3> const kKeys = [] {
        auto const make = [](UOVVector const& v) {
            return uovKeyOfVector(v.seed, v.keyID, v.validatorReference);
        };
        return std::array{make(kVectors[0]), make(kVectors[1]), make(kVectors[2])};
    }();
    return kKeys.at(i);
}

/**
 * The key of `kWalletVector`, made once for the process.
 *
 * @return The key.
 * @throws std::runtime_error when the made key differs from the vector.
 */
inline UOVValidatorKey const&
uovWalletKey()
{
    static UOVValidatorKey const kKey =
        uovKeyOfVector(kWalletVector.seed, kWalletVector.keyID, kWalletVector.validatorReference);
    return kKey;
}

/**
 * Key `n` of a pool for tests that need more keys than the vectors give. Its
 * seed is SHA-512-half of `n`, so a test gets the same key in every run. The
 * key is made once for the process and stays in the process-wide key caches,
 * so a test that reads those caches uses another key.
 *
 * @param n The index of the key.
 * @return The key.
 */
inline UOVValidatorKey const&
uovKey(std::size_t n)
{
    static std::mutex kMutex;
    static std::map<std::size_t, UOVValidatorKey> kKeys;
    std::scoped_lock const lock{kMutex};
    auto it = kKeys.find(n);
    if (it == kKeys.end())
    {
        auto const seed = sha512Half(n);
        it = kKeys.emplace(n, uovValidatorKey(SecretKey{Slice(seed.data(), seed.size())})).first;
    }
    return it->second;
}

/**
 * A validator reference that names no key: 0xF2 and SHA-512-half of `i`.
 *
 * @param i The index of the reference.
 * @return The reference.
 */
inline PublicKey
uovReferenceOfIndex(std::size_t i)
{
    Blob bytes(1, uov::kValidatorReferencePrefix);
    auto const hash = sha512Half(i);
    bytes.insert(bytes.end(), hash.begin(), hash.end());
    return PublicKey{makeSlice(bytes)};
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
    auto sig = uov::sign(uov::ParameterSet::UovIp, seed, data);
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
    auto sig = uov::sign(*key.secret, data);
    if (!sig)
        Throw<std::runtime_error>("uovSign: uov signing failed");
    return std::move(*sig);
}

/**
 * The signature of a validator list blob by a uov key.
 *
 * @param signing The key.
 * @param blob The blob, as base64.
 * @return The signature over the decoded blob, as hex.
 */
inline std::string
uovListSignature(UOVValidatorKey const& signing, std::string const& blob)
{
    return strHex(uovSign(signing, makeSlice(base64Decode(blob))));
}

/**
 * The bytes a manifest signature signs.
 *
 * @param st The manifest.
 * @return The manifest prefix and the fields of `st` that are signed.
 */
inline Serializer
manifestSigningData(STObject const& st)
{
    Serializer data;
    data.add32(HashPrefix::Manifest);
    st.addWithoutSigningFields(data);
    return data;
}

/**
 * Serialize a manifest.
 *
 * @param st The manifest.
 * @return The bytes of `st`.
 */
inline std::string
serialized(STObject const& st)
{
    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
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

    auto const data = manifestSigningData(st);
    st[sfSignature] = makeSlice(uovSign(signing, data.slice()));

    sign(st, HashPrefix::Manifest, *masterType, master.second, sfMasterSignature);

    return serialized(st);
}

/**
 * Serialize a manifest whose master key is the uov key `master`, as a
 * validator-list publisher's is, signed by both keys.
 *
 * @param master The uov master key.
 * @param signing The signing key: a uov key, or a key pair of any other type.
 * @param sequence The manifest sequence.
 * @param domain The domain of a manifest with a uov signing key; an empty
 *     string sets no domain.
 * @return The serialized manifest.
 */
/** @{ */
inline std::string
uovMasterManifest(
    UOVValidatorKey const& master,
    UOVValidatorKey const& signing,
    std::uint32_t sequence,
    std::string_view domain = {})
{
    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = makeSlice(master.keyForm);
    st[sfSigningPubKey] = makeSlice(signing.keyForm);
    if (!domain.empty())
        st[sfDomain] = Slice(domain.data(), domain.size());

    auto const data = manifestSigningData(st);
    st[sfSignature] = makeSlice(uovSign(signing, data.slice()));
    st[sfMasterSignature] = makeSlice(uovSign(master, data.slice()));

    return serialized(st);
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

    auto const data = manifestSigningData(st);
    st[sfMasterSignature] = makeSlice(uovSign(master, data.slice()));

    return serialized(st);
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

    auto const data = manifestSigningData(st);
    st[sfMasterSignature] = makeSlice(uovSign(master, data.slice()));

    return serialized(st);
}

/**
 * Serialize a manifest of a master key that the key did not sign, followed
 * by the key form of the key that did.
 *
 * The object names `master`. Its master signature is by `forger`. After the
 * object come an end-of-object marker, four bytes and an sfPublicKey field
 * that holds the key form of `forger`. No server may take that key form for
 * the master key.
 *
 * @param master The master key that the manifest names: a key of any type, or
 *     a key form.
 * @param forger The uov key that signs as the master key.
 * @param sequence The manifest sequence; the largest makes a revocation.
 * @param signing The signing key that the object names and that signs it: a
 *     uov key, or a key pair of any other type. Without it the object names
 *     no signing key, as a revocation does.
 * @return The serialized bytes.
 */
/** @{ */
inline std::string
manifestWithKeyFormAfterObject(
    Slice const& master,
    UOVValidatorKey const& forger,
    std::uint32_t sequence,
    UOVValidatorKey const* signing = nullptr)
{
    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = master;
    if (signing != nullptr)
        st[sfSigningPubKey] = makeSlice(signing->keyForm);

    auto const data = manifestSigningData(st);
    if (signing != nullptr)
        st[sfSignature] = makeSlice(uovSign(*signing, data.slice()));
    st[sfMasterSignature] = makeSlice(uovSign(forger, data.slice()));

    STObject after(sfGeneric);
    after[sfPublicKey] = makeSlice(forger.keyForm);
    return serialized(st) + '\xE1' + std::string(4, '\0') + serialized(after);
}

inline std::string
manifestWithKeyFormAfterObject(
    Slice const& master,
    UOVValidatorKey const& forger,
    std::uint32_t sequence,
    std::pair<PublicKey, SecretKey> const& signing)
{
    auto const signingType = publicKeyType(signing.first);
    if (!signingType)
        Throw<std::invalid_argument>("manifestWithKeyFormAfterObject: unknown signing key type");

    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = master;
    st[sfSigningPubKey] = signing.first;
    sign(st, HashPrefix::Manifest, *signingType, signing.second);
    st[sfMasterSignature] = makeSlice(uovSign(forger, manifestSigningData(st).slice()));

    STObject after(sfGeneric);
    after[sfPublicKey] = makeSlice(forger.keyForm);
    return serialized(st) + '\xE1' + std::string(4, '\0') + serialized(after);
}
/** @} */

}  // namespace xrpl::test::jtx
