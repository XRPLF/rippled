#include <xrpl/server/Manifest.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SOTemplate.h>
#include <xrpl/protocol/STExchange.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/rdb/DatabaseCon.h>
#include <xrpl/server/Wallet.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl {

std::string
to_string(Manifest const& m)
{
    auto const mk = toNodePublicText(m.masterKey);

    if (m.revoked())
        return "Revocation Manifest " + mk;

    if (!m.signingKey)
        Throw<std::runtime_error>(std::format("No SigningKey in manifest {}", mk));

    return "Manifest " + mk + " (" + std::to_string(m.sequence) + ": " +
        toNodePublicText(*m.signingKey) + ")";
}

namespace {

// The key a manifest key field names, and its key form when it is a uov key,
// which a PublicKey holds as its validator reference.
std::optional<std::pair<PublicKey, std::shared_ptr<Blob const>>>
manifestKey(Blob field)
{
    auto const slice = makeSlice(field);
    if (pq::isInlineKey(slice))
    {
        auto const reference = pq::makeValidatorReference(slice);
        return std::make_pair(
            PublicKey(makeSlice(reference)), std::make_shared<Blob const>(std::move(field)));
    }
    if (!publicKeyType(slice))
        return std::nullopt;
    return std::make_pair(PublicKey(slice), std::shared_ptr<Blob const>());
}

}  // namespace

std::optional<Manifest>
deserializeManifest(Slice s, beast::Journal journal, std::size_t maxBytes)
{
    if (s.empty())
        return std::nullopt;

    // A valid manifest has a fixed maximum size, so reject anything larger
    // before parsing it.
    if (s.size() > maxBytes)
        return std::nullopt;

    static SOTemplate const kManifestFormat{
        // A manifest must include:
        // - the master public key
        {sfPublicKey, SoeRequired},

        // - a signature with that public key
        {sfMasterSignature, SoeRequired},

        // - a sequence number
        {sfSequence, SoeRequired},

        // It may, optionally, contain:
        // - a version number which defaults to 0
        {sfVersion, SoeDefault},

        // - a domain name
        {sfDomain, SoeOptional},

        // - an ephemeral signing key that can be changed as necessary
        {sfSigningPubKey, SoeOptional},

        // - a signature using the ephemeral signing key, if it is present
        {sfSignature, SoeOptional},
    };

    try
    {
        SerialIter sit{s};
        STObject st{sit, sfGeneric};

        st.applyTemplate(kManifestFormat);

        // We only understand "version 0" manifests at this time:
        if (st.isFieldPresent(sfVersion) && st.getFieldU16(sfVersion) != 0)
            return std::nullopt;

        auto const master = manifestKey(st.getFieldVL(sfPublicKey));

        if (!master)
            return std::nullopt;

        PublicKey const& masterKey = master->first;
        std::uint32_t const seq = st.getFieldU32(sfSequence);

        std::string domain;

        std::optional<PublicKey> signingKey;
        std::shared_ptr<Blob const> signingKeyForm;

        if (st.isFieldPresent(sfDomain))
        {
            auto const d = st.getFieldVL(sfDomain);

            domain.assign(reinterpret_cast<char const*>(d.data()), d.size());

            if (!isProperlyFormedTomlDomain(domain))
                return std::nullopt;
        }

        bool const hasEphemeralKey = st.isFieldPresent(sfSigningPubKey);
        bool const hasEphemeralSig = st.isFieldPresent(sfSignature);

        if (Manifest::revoked(seq))
        {
            // Revocation manifests should not specify a new signing key
            // or a signing key signature.
            if (hasEphemeralKey)
                return std::nullopt;

            if (hasEphemeralSig)
                return std::nullopt;
        }
        else
        {
            // Regular manifests should contain a signing key and an
            // associated signature.
            if (!hasEphemeralKey)
                return std::nullopt;

            if (!hasEphemeralSig)
                return std::nullopt;

            auto const signing = manifestKey(st.getFieldVL(sfSigningPubKey));

            if (!signing)
                return std::nullopt;

            signingKey = signing->first;
            signingKeyForm = signing->second;

            // The signing and master keys can't be the same
            if (*signingKey == masterKey)
                return std::nullopt;
        }

        std::string const serialized(reinterpret_cast<char const*>(s.data()), s.size());

        // If the manifest is revoked, then the signingKey will be unseated
        Manifest m(serialized, masterKey, signingKey, seq, domain);
        m.masterKeyForm = master->second;
        m.signingKeyForm = std::move(signingKeyForm);
        return m;
    }
    catch (std::exception const& ex)
    {
        JLOG(journal.error()) << "Exception in " << __func__ << ": " << ex.what();
        return std::nullopt;
    }
}

bool
manifestKeysEnabled(
    Manifest const& m,
    bool quantumEnabled,
    bool uovEnabled,
    bool falconEnabled,
    bool shrincsEnabled,
    bool sphincsEnabled)
{
    // A key held as a PublicKey: secp256k1 or Ed25519, or dilithium with Quantum.
    // A falcon key needs QuantumFalcon.
    // A shrincs key needs QuantumShrincs.
    // A sphincs key needs QuantumSphincs.
    auto const keyEnabled =
        [quantumEnabled, falconEnabled, shrincsEnabled, sphincsEnabled](PublicKey const& key) {
            if (publicKeyType(key) == KeyType::Shrincs)
                return shrincsEnabled;
            if (publicKeyType(key) == KeyType::Sphincs)
                return sphincsEnabled;
            if (publicKeyType(key) == KeyType::Falcon)
                return falconEnabled;
            return enabledPublicKeyType(key.slice()) ||
                (quantumEnabled && publicKeyType(key) == KeyType::Dilithium);
        };

    if (m.masterKeyForm ? !uovEnabled : !keyEnabled(m.masterKey))
        return false;

    if (!m.signingKey)
        return true;

    if (m.signingKeyForm)
        return uovEnabled;

    return !m.masterKeyForm && keyEnabled(*m.signingKey);
}

std::optional<PublicKey>
manifestMasterReference(Slice const& serialized)
{
    try
    {
        SerialIter sit(serialized);
        int type = 0;
        int field = 0;
        sit.getFieldID(type, field);
        if (type == sfVersion.fieldType && field == sfVersion.fieldValue)
        {
            std::ignore = sit.get16();
            sit.getFieldID(type, field);
        }
        if (type != sfSequence.fieldType || field != sfSequence.fieldValue)
            return std::nullopt;
        std::ignore = sit.get32();
        sit.getFieldID(type, field);
        if (type != sfPublicKey.fieldType || field != sfPublicKey.fieldValue)
            return std::nullopt;
        auto const keyForm = sit.getSlice(sit.getVLDataLength());
        if (!pq::isInlineKey(keyForm))
            return std::nullopt;
        return PublicKey(makeSlice(pq::makeValidatorReference(keyForm)));
    }
    catch (std::exception const&)
    {
        return std::nullopt;
    }
}

bool
validatorKeysEnabled(Manifest const& m, Rules const& rules)
{
    return manifestKeysEnabled(
        m,
        rules.enabled(featureQuantum),
        pq::isEnabled(rules),
        rules.enabled(featureQuantumFalcon),
        rules.enabled(featureQuantumShrincs),
        rules.enabled(featureQuantumSphincs));
}

std::size_t
maxManifestBytes(Rules const& rules)
{
    if (pq::isEnabled(rules))
        return kMaxManifestBytes;
    return rules.enabled(featureQuantum) ? kMaxDilithiumManifestBytes : kMaxClassicalManifestBytes;
}

template <class Stream>
Stream&
logMftAct(Stream& s, std::string const& action, PublicKey const& pk, std::uint32_t seq)
{
    s << "Manifest: " << action << ";Pk: " << toBase58(TokenType::NodePublic, pk) << ";Seq: " << seq
      << ";";
    return s;
}

template <class Stream>
Stream&
logMftAct(
    Stream& s,
    std::string const& action,
    PublicKey const& pk,
    std::uint32_t seq,
    std::uint32_t oldSeq)
{
    s << "Manifest: " << action << ";Pk: " << toBase58(TokenType::NodePublic, pk) << ";Seq: " << seq
      << ";OldSeq: " << oldSeq << ";";
    return s;
}

bool
Manifest::verify(pq::ExpandedKey* signingKeyExpanded, pq::ExpandedKey* masterKeyExpanded) const
{
    STObject st(sfGeneric);
    SerialIter sit(serialized.data(), serialized.size());
    st.set(sit);

    // The manifest must either have a signing key or be revoked.  This check
    // prevents us from accessing an unseated signingKey in the next check.
    if (!revoked() && !signingKey)
        return false;

    // A uov key verifies with its key form; its PublicKey is a reference. The expansion that
    // the check of a key form used goes to `expanded`, when not null.
    auto const verifies = [&st](
                              PublicKey const& key,
                              std::shared_ptr<Blob const> const& form,
                              SF_VL const& sigField,
                              pq::ExpandedKey* expanded) {
        if (!form)
            return xrpl::verify(st, HashPrefix::Manifest, key, sigField);
        auto const sig = get(st, sigField);
        if (!sig)
            return false;
        Serializer data;
        data.add32(HashPrefix::Manifest);
        st.addWithoutSigningFields(data);
        auto pk =
            pq::verifyExpanded(makeSlice(*form), data.slice(), Slice(sig->data(), sig->size()));
        bool const verified = static_cast<bool>(pk);
        if (expanded != nullptr)
            *expanded = std::move(pk);
        return verified;
    };

    // Signing key and signature are not required for
    // master key revocations
    if (!revoked() && !verifies(*signingKey, signingKeyForm, sfSignature, signingKeyExpanded))
        return false;

    return verifies(masterKey, masterKeyForm, sfMasterSignature, masterKeyExpanded);
}

UInt256
Manifest::hash() const
{
    STObject st(sfGeneric);
    SerialIter sit(serialized.data(), serialized.size());
    st.set(sit);
    return st.getHash(HashPrefix::Manifest);
}

bool
Manifest::revoked() const
{
    /*
        The maximum possible sequence number means that the master key
        has been revoked.
    */
    return revoked(sequence);
}

bool
Manifest::revoked(std::uint32_t sequence)
{
    // The maximum possible sequence number means that the master key has
    // been revoked.
    return sequence == std::numeric_limits<std::uint32_t>::max();
}

std::optional<Blob>
Manifest::getSignature() const
{
    STObject st(sfGeneric);
    SerialIter sit(serialized.data(), serialized.size());
    st.set(sit);
    if (!get(st, sfSignature))
        return std::nullopt;
    return st.getFieldVL(sfSignature);
}

Blob
Manifest::getMasterSignature() const
{
    STObject st(sfGeneric);
    SerialIter sit(serialized.data(), serialized.size());
    st.set(sit);
    return st.getFieldVL(sfMasterSignature);
}

STObject
makeManifestFields(
    PublicKey const& masterKey,
    PublicKey const& signingKey,
    std::uint32_t sequence,
    std::string const& domain)
{
    // Refuses what deserializeManifest would reject.
    if (sequence == std::numeric_limits<std::uint32_t>::max())
        Throw<std::invalid_argument>("Manifest sequence is the revocation sequence");
    if (signingKey == masterKey)
        Throw<std::invalid_argument>("Manifest signing key is the master key");
    if (!domain.empty() && !isProperlyFormedTomlDomain(domain))
        Throw<std::invalid_argument>("Manifest domain is not properly formed: " + domain);

    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = masterKey;
    st[sfSigningPubKey] = signingKey;
    if (!domain.empty())
        st[sfDomain] = makeSlice(domain);
    return st;
}

STObject
makeRevocationFields(PublicKey const& masterKey)
{
    STObject st(sfGeneric);
    st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
    st[sfPublicKey] = masterKey;
    return st;
}

Blob
manifestSigningData(STObject const& fields)
{
    Serializer s;
    s.add32(HashPrefix::Manifest);
    fields.addWithoutSigningFields(s);
    return s.peekData();
}

namespace {

// Signs with the key the secret derives, of the type of key; every PublicKey
// has a type, so value_or never falls back.
Buffer
signAsKeyType(PublicKey const& key, SecretKey const& secret, Slice const& data)
{
    return sign(publicKeyType(key).value_or(KeyType::Secp256k1), secret, data);
}

std::string
serializeManifest(STObject const& st)
{
    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}

}  // namespace

std::string
makeManifest(
    PublicKey const& masterKey,
    SecretKey const& masterSecret,
    PublicKey const& signingKey,
    SecretKey const& signingSecret,
    std::uint32_t sequence,
    std::string const& domain)
{
    auto st = makeManifestFields(masterKey, signingKey, sequence, domain);
    auto const data = manifestSigningData(st);
    set(st, sfSignature, signAsKeyType(signingKey, signingSecret, makeSlice(data)));
    set(st, sfMasterSignature, signAsKeyType(masterKey, masterSecret, makeSlice(data)));
    return serializeManifest(st);
}

std::string
makeRevocation(PublicKey const& masterKey, SecretKey const& masterSecret)
{
    auto st = makeRevocationFields(masterKey);
    set(st,
        sfMasterSignature,
        signAsKeyType(masterKey, masterSecret, makeSlice(manifestSigningData(st))));
    return serializeManifest(st);
}

std::optional<ValidatorToken>
loadValidatorToken(std::vector<std::string> const& blob, beast::Journal journal)
{
    try
    {
        std::string tokenStr;

        tokenStr.reserve(
            std::accumulate(
                blob.cbegin(),
                blob.cend(),
                std::size_t(0),
                [](std::size_t init, std::string const& s) { return init + s.size(); }));

        for (auto const& line : blob)
            tokenStr += trimWhitespace(line);

        tokenStr = base64Decode(tokenStr);

        json::Reader r;
        json::Value token;

        if (r.parse(tokenStr, token))
        {
            auto const m = token.get("manifest", json::Value{});
            auto const k = token.get("validation_secret_key", json::Value{});

            if (m.isString() && k.isString())
            {
                auto const key = strUnHex(k.asString());

                if (key &&
                    (key->size() == SecretKey::kSize || key->size() == SecretKey::kDilithiumSize ||
                     key->size() == SecretKey::kFalconSize ||
                     key->size() == SecretKey::kSphincsSize))
                {
                    return ValidatorToken{
                        .manifest = m.asString(),
                        .validationSecret = makeSlice(*key),
                    };
                }

                // A SHRINCS token holds the 48-byte SHRINCS seed of the signing key.
                if (auto sk = key ? shrincsValidatorSecretKey(makeSlice(*key)) : std::nullopt)
                {
                    return ValidatorToken{
                        .manifest = m.asString(),
                        .validationSecret = std::move(*sk),
                    };
                }
            }
        }

        return std::nullopt;
    }
    catch (std::exception const& ex)
    {
        JLOG(journal.error()) << "Exception in " << __func__ << ": " << ex.what();
        return std::nullopt;
    }
}

std::optional<PublicKey>
ManifestCache::getSigningKey(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};
    auto const iter = map_.find(pk);

    if (iter != map_.end() && !iter->second.revoked())
        return iter->second.signingKey;

    return pk;
}

PublicKey
ManifestCache::getMasterKey(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};

    if (auto const iter = signingToMasterKeys_.find(pk); iter != signingToMasterKeys_.end())
        return iter->second;

    return pk;
}

std::shared_ptr<Blob const>
ManifestCache::getSigningKeyForm(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};

    auto const master = signingToMasterKeys_.find(pk);
    if (master == signingToMasterKeys_.end())
        return {};

    auto const iter = map_.find(master->second);
    if (iter == map_.end() || !iter->second.signingKeyForm)
        return {};

    return iter->second.signingKeyForm;
}

std::optional<std::uint32_t>
ManifestCache::getSequence(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};
    auto const iter = map_.find(pk);

    if (iter != map_.end() && !iter->second.revoked())
        return iter->second.sequence;

    return std::nullopt;
}

std::optional<std::string>
ManifestCache::getDomain(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};
    auto const iter = map_.find(pk);

    if (iter != map_.end() && !iter->second.revoked())
        return iter->second.domain;

    return std::nullopt;
}

std::optional<std::string>
ManifestCache::getManifest(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};
    auto const iter = map_.find(pk);

    if (iter != map_.end() && !iter->second.revoked())
        return iter->second.serialized;

    return std::nullopt;
}

bool
ManifestCache::revoked(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};
    auto const iter = map_.find(pk);

    if (iter != map_.end())
        return iter->second.revoked();

    return false;
}

std::optional<std::pair<std::uint32_t, std::string>>
ManifestCache::getRawManifest(PublicKey const& pk) const
{
    std::shared_lock const lock{mutex_};

    if (auto const iter = map_.find(pk); iter != map_.end())
        return std::make_pair(iter->second.sequence, iter->second.serialized);

    return std::nullopt;
}

std::optional<Manifest>
manifestFromLedgerEntry(STLedgerEntry const& sle, beast::Journal j)
{
    // The object is a lossless mirror written by SetManifest::doApply, so this
    // round-trip is byte-identical to the blob the master key signed and
    // verify() succeeds, or the manifest is discarded. Presence matters:
    // sfVersion is SoeDefault in the manifest format and must not be added
    // when absent.
    STObject st{sfGeneric};
    st.setFieldU32(sfSequence, sle.getFieldU32(sfSequence));
    st.setFieldVL(sfPublicKey, sle.getFieldVL(sfPublicKey));
    st.setFieldVL(sfMasterSignature, sle.getFieldVL(sfMasterSignature));
    for (auto const& sf : {std::cref(sfSigningPubKey), std::cref(sfSignature), std::cref(sfDomain)})
    {
        if (sle.isFieldPresent(sf.get()))
            st.setFieldVL(sf.get(), sle.getFieldVL(sf.get()));
    }
    if (sle.isFieldPresent(sfVersion))
        st.setFieldU16(sfVersion, sle.getFieldU16(sfVersion));

    return deserializeManifest(st, j);
}

std::size_t
ManifestCache::applyLedger(ManifestLedgerReader const& read, HashSet<PublicKey> const& masterKeys)
{
    std::size_t accepted = 0;

    for (auto const& pk : masterKeys)
    {
        auto const sle = read(keylet::manifest(pk));
        if (!sle || sle->getType() != ltMANIFEST)
            continue;

        // Cheap reject before rebuilding: applyManifest() would call this
        // stale anyway, and the signature check is the expensive part.
        if (auto const seq = getSequence(pk); seq && *seq >= sle->getFieldU32(sfSequence))
            continue;

        if (auto mo = manifestFromLedgerEntry(*sle, j_); mo &&
            applyManifest(std::move(*mo), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted)
            ++accepted;
    }

    return accepted;
}

std::optional<PublicKey>
ManifestCache::applyLedgerSigningKey(
    ManifestLedgerReader const& read,
    std::uint32_t ledgerSeq,
    PublicKey const& signingKey)
{
    auto const held = [this, &signingKey]() -> std::optional<PublicKey> {
        std::shared_lock const lock{mutex_};

        if (auto const iter = signingToMasterKeys_.find(signingKey);
            iter != signingToMasterKeys_.end())
            return iter->second;

        return std::nullopt;
    };

    // A manifest for this key may have arrived by gossip or in a published
    // list while the caller was deciding to ask.
    if (auto const known = held())
        return known;

    {
        std::scoped_lock const lock{mutex_};

        if (probed_.size() >= kProbeLimit)
            probed_.clear();

        // One read per key per ledger. Reaching here already cost the sender a
        // signature and this node a verification, so the read is not the
        // cheapest thing an unknown key can ask for; the cap is to stop
        // repeating it, not to stop anyone.
        auto const [iter, inserted] = probed_.try_emplace(signingKey, ledgerSeq);
        if (!inserted && iter->second == ledgerSeq)
            return std::nullopt;

        iter->second = ledgerSeq;
    }

    auto const sle = read(keylet::manifest(signingKey));
    if (!sle || sle->getType() != ltMANIFEST)
        return std::nullopt;

    // Every manifest is written at both its master and its ephemeral keylet,
    // so an object here is either the manifest naming signingKey as its
    // ephemeral key -- the case worth having -- or the manifest of a master
    // key that is what was asked about. Ingesting either is correct, and
    // applyManifest() verifies both signatures, so nothing found here can
    // assert a binding its key holder did not sign for.
    if (auto mo = manifestFromLedgerEntry(*sle, j_))
        std::ignore = applyManifest(std::move(*mo), ManifestRateLimitCapPolicy::Capped);

    // Only a signing key resolves: a master key is its own master.
    return held();
}

ManifestDisposition
ManifestCache::applyManifest(Manifest m, ManifestRateLimitCapPolicy const cap)
{
    bool const uncapped = cap == ManifestRateLimitCapPolicy::Uncapped;

    // The signature is checked only on the first `prewriteCheck` run (under the
    // read lock). It is expensive, so `checkSignature` is cleared the first
    // time it is read; the second run (under the write lock) skips it.
    bool checkSignature = true;
    // The expansions of uov keys that the signature check made.
    pq::ExpandedKey signingKeyExpanded;
    pq::ExpandedKey masterKeyExpanded;

    // Check the manifest against the conditions that do not require a
    // `unique_lock` (write lock) on the `mutex_`.
    auto const prewriteCheck = [this, &m, &checkSignature, &signingKeyExpanded, &masterKeyExpanded](
                                   auto const& iter,
                                   auto const& lock) -> std::optional<ManifestDisposition> {
        XRPL_ASSERT(lock.owns_lock(), "xrpl::ManifestCache::applyManifest::prewriteCheck : locked");
        (void)lock;  // not used. parameter is present to ensure the mutex is
                     // locked when the lambda is called.
        if (iter != map_.end() && m.sequence <= iter->second.sequence)
        {
            // We received a manifest whose sequence number is not strictly
            // greater than the one we already know about. This can happen in
            // several cases including when we receive manifests from a peer who
            // doesn't have the latest data.
            if (auto stream = j_.debug())
                logMftAct(stream, "Stale", m.masterKey, m.sequence, iter->second.sequence);
            return ManifestDisposition::Stale;
        }

        if (checkSignature)
        {
            checkSignature = false;
            if (!m.verify(&signingKeyExpanded, &masterKeyExpanded))
            {
                if (auto stream = j_.warn())
                    logMftAct(stream, "Invalid", m.masterKey, m.sequence);
                return ManifestDisposition::Invalid;
            }
        }

        // If the master key associated with a manifest is or might be
        // compromised and is, therefore, no longer trustworthy.
        //
        // A manifest revocation essentially marks a manifest as compromised. By
        // setting the sequence number to the highest value possible, the
        // manifest is effectively neutered and cannot be superseded by a forged
        // one.
        bool const revoked = m.revoked();

        if (auto stream = j_.warn(); stream && revoked)
            logMftAct(stream, "Revoked", m.masterKey, m.sequence);

        // Sanity check: the master key of this manifest should not be used as
        // the ephemeral key of another manifest:
        if (auto const x = signingToMasterKeys_.find(m.masterKey); x != signingToMasterKeys_.end())
        {
            JLOG(j_.warn()) << to_string(m) << ": Master key already used as ephemeral key for "
                            << toBase58(TokenType::NodePublic, x->second);

            return ManifestDisposition::BadMasterKey;
        }

        if (!revoked)
        {
            if (!m.signingKey)
            {
                JLOG(j_.warn()) << to_string(m)
                                << ": is not revoked and the manifest has no "
                                   "signing key. Hence, the manifest is "
                                   "invalid";
                return ManifestDisposition::Invalid;
            }

            // Sanity check: the ephemeral key of this manifest should not be
            // used as the master or ephemeral key of another manifest:
            if (auto const x = signingToMasterKeys_.find(*m.signingKey);
                x != signingToMasterKeys_.end())
            {
                JLOG(j_.warn()) << to_string(m)
                                << ": Ephemeral key already used as ephemeral key for "
                                << toBase58(TokenType::NodePublic, x->second);

                return ManifestDisposition::BadEphemeralKey;
            }

            if (auto const x = map_.find(*m.signingKey); x != map_.end())
            {
                JLOG(j_.warn()) << to_string(m) << ": Ephemeral key used as master key for "
                                << to_string(x->second);

                return ManifestDisposition::BadEphemeralKey;
            }
        }

        return std::nullopt;
    };

    // Reject a brand-new manifest for an unlisted key once the untrusted cap
    // is full. Updates to a cached key and uncapped manifests always pass.
    // Called under both the read and write lock, since the cap can be reached
    // between the two. The lock param enforces that.
    auto const atUntrustedCap = [this, &m, uncapped](auto const& iter, auto const& lock) {
        XRPL_ASSERT(
            lock.owns_lock(), "xrpl::ManifestCache::applyManifest::atUntrustedCap : locked");
        (void)lock;  // not used. parameter is present to ensure the mutex is
                     // locked when the lambda is called.
        if (iter == map_.end() && !uncapped && untrustedKeys_.size() >= maxUntrustedCount_)
        {
            // Log each rejection at debug, but warn only once per interval so a
            // flood does not fill the log.
            if (auto stream = j_.debug())
                logMftAct(stream, "UntrustedCapacity", m.masterKey, m.sequence);
            if (auto const n = untrustedRejectCount_.fetch_add(1) + 1;
                n % kUntrustedRejectCount == 0)
            {
                JLOG(j_.warn()) << "Untrusted manifest cap reached; " << n
                                << " manifests rejected so far";
            }
            return true;
        }
        return false;
    };

    {
        std::shared_lock const sl{mutex_};
        auto const iter = map_.find(m.masterKey);

        if (atUntrustedCap(iter, sl))
            return ManifestDisposition::UntrustedCapacity;

        if (auto d = prewriteCheck(iter, sl); d.has_value())
            return *d;
    }

    // A listed or configured validator's uov key stays expanded while its
    // manifest is current. An unlisted validator's key enters a cache of
    // bounded size, so its proposals and validations do not expand it each
    // time. The manifest's signatures verified above, so the key may enter a
    // cache; it is expanded before the write lock.
    // The check of the signing key's signature expanded it: that expansion is kept, not a
    // second one.
    auto const expanded = uncapped && m.signingKeyForm
        ? pq::retainExpandedKey(makeSlice(*m.signingKeyForm), signingKeyExpanded)
        : pq::ExpandedKey{};
    if (!uncapped && m.signingKeyForm)
        std::ignore = pq::cacheManifestKey(makeSlice(*m.signingKeyForm), signingKeyExpanded);
    // A uov master key is held or cached the same way, so the master's next manifest does not
    // expand it again.
    auto const expandedMaster = uncapped && m.masterKeyForm
        ? pq::retainExpandedKey(makeSlice(*m.masterKeyForm), masterKeyExpanded)
        : pq::ExpandedKey{};
    if (!uncapped && m.masterKeyForm)
        std::ignore = pq::cacheManifestKey(makeSlice(*m.masterKeyForm), masterKeyExpanded);

    std::unique_lock const sl{mutex_};
    auto const iter = map_.find(m.masterKey);

    // Re-check the cap under the write lock: the cache may have grown while the
    // read lock above was released.
    if (atUntrustedCap(iter, sl))
        return ManifestDisposition::UntrustedCapacity;

    // Since we released the previously held read lock, it's possible that the
    // collections have been written to. This means we need to run
    // `prewriteCheck` again. This re-does work, but `prewriteCheck` is
    // relatively inexpensive to run, and doing it this way allows us to run
    // `prewriteCheck` under a `shared_lock` above.
    // Note, the signature has already been checked above, so it
    // doesn't need to happen again (signature checks are somewhat expensive).
    // Note: It's a mistake to use an upgradable lock. This is a recipe for
    // deadlock.
    if (auto d = prewriteCheck(iter, sl); d.has_value())
        return *d;

    bool const revoked = m.revoked();
    // This is the first manifest we are seeing for a master key. This should
    // only ever happen once per validator run.
    if (iter == map_.end())
    {
        if (auto stream = j_.info())
            logMftAct(stream, "AcceptedNew", m.masterKey, m.sequence);

        if (!revoked)
        {
            signingToMasterKeys_.emplace(
                *m.signingKey, m.masterKey);  // NOLINT(bugprone-unchecked-optional-access)
                                              // non-revoked manifest always has signingKey
        }

        auto const masterKey = m.masterKey;

        // Count this key against the untrusted cap. Uncapped keys (listed,
        // configured, or DB-loaded) are not tracked.
        if (!uncapped)
            untrustedKeys_.insert(masterKey);

        if (expanded)
            expandedKeys_[masterKey] = expanded;
        if (expandedMaster)
            expandedMasterKeys_[masterKey] = expandedMaster;

        map_.emplace(masterKey, std::move(m));

        // Something has changed. Keep track of it.
        seq_++;

        return ManifestDisposition::Accepted;
    }

    // An ephemeral key was revoked and superseded by a new key. This is
    // expected, but should happen infrequently.
    if (auto stream = j_.info())
        logMftAct(stream, "AcceptedUpdate", m.masterKey, m.sequence, iter->second.sequence);

    // If this key was counted against the cap but now arrives uncapped, free
    // its slot without waiting for promoteToTrusted.
    if (uncapped)
        untrustedKeys_.erase(m.masterKey);

    signingToMasterKeys_.erase(
        *iter->second.signingKey);  // NOLINT(bugprone-unchecked-optional-access) prewriteCheck
                                    // ensures old manifest is not revoked

    if (!revoked)
    {
        signingToMasterKeys_.emplace(
            *m.signingKey, m.masterKey);  // NOLINT(bugprone-unchecked-optional-access)
                                          // non-revoked manifest always has signingKey
    }

    if (expanded)
    {
        expandedKeys_[m.masterKey] = expanded;
    }
    else
    {
        expandedKeys_.erase(m.masterKey);
    }
    if (expandedMaster)
        expandedMasterKeys_[m.masterKey] = expandedMaster;

    iter->second = std::move(m);

    // Something has changed. Keep track of it.
    seq_++;

    return ManifestDisposition::Accepted;
}

void
ManifestCache::promoteToTrusted(PublicKey const& pk)
{
    // A newly listed validator's uov key stays expanded from now on. It is
    // expanded before the write lock is taken.
    std::shared_ptr<Blob const> form;
    std::shared_ptr<Blob const> masterForm;
    {
        std::shared_lock const lock{mutex_};
        if (auto const iter = map_.find(pk); iter != map_.end())
        {
            form = iter->second.signingKeyForm;
            masterForm = iter->second.masterKeyForm;
        }
    }
    auto const expanded = form ? pq::retainExpandedKey(makeSlice(*form)) : pq::ExpandedKey{};
    auto const expandedMaster =
        masterForm ? pq::retainExpandedKey(makeSlice(*masterForm)) : pq::ExpandedKey{};

    // Frees the key's untrusted slot; a no-op (and idempotent) if the key was
    // never counted. Not re-added on de-listing, so list/de-list cannot grow
    // the count.
    std::unique_lock const sl{mutex_};
    untrustedKeys_.erase(pk);

    // Keep the expansion only if the manifest did not change meanwhile.
    if (auto const iter = map_.find(pk);
        expanded && iter != map_.end() && iter->second.signingKeyForm == form)
        expandedKeys_[pk] = expanded;
    if (expandedMaster && map_.contains(pk))
        expandedMasterKeys_[pk] = expandedMaster;
}

void
ManifestCache::releaseExpandedKey(PublicKey const& pk)
{
    std::unique_lock const sl{mutex_};
    expandedKeys_.erase(pk);
    expandedMasterKeys_.erase(pk);
}

void
ManifestCache::load(DatabaseCon& dbCon, std::string const& dbTable, Rules const& rules)
{
    auto db = dbCon.checkoutDb();
    xrpl::getManifests(*db, dbTable, *this, rules, j_);
}

bool
ManifestCache::load(
    DatabaseCon& dbCon,
    std::string const& dbTable,
    Rules const& rules,
    std::string const& configManifest,
    std::vector<std::string> const& configRevocation)
{
    load(dbCon, dbTable, rules);

    if (!configManifest.empty())
    {
        auto mo = deserializeManifest(base64Decode(configManifest));
        if (!mo)
        {
            JLOG(j_.error()) << "Malformed validator_token in config";
            return false;
        }

        if (mo->revoked())
        {
            JLOG(j_.warn()) << "Configured manifest revokes public key";
        }

        if (applyManifest(std::move(*mo), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Invalid)
        {
            JLOG(j_.error()) << "Manifest in config was rejected";
            return false;
        }
    }

    if (!configRevocation.empty())
    {
        std::string revocationStr;
        revocationStr.reserve(
            std::accumulate(
                configRevocation.cbegin(),
                configRevocation.cend(),
                std::size_t(0),
                [](std::size_t init, std::string const& s) { return init + s.size(); }));

        for (auto const& line : configRevocation)
            revocationStr += trimWhitespace(line);

        auto mo = deserializeManifest(base64Decode(revocationStr));

        if (!mo || !mo->revoked() ||
            applyManifest(std::move(*mo), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Invalid)
        {
            JLOG(j_.error()) << "Invalid validator key revocation in config";
            return false;
        }
    }

    return true;
}

void
ManifestCache::save(
    DatabaseCon& dbCon,
    std::string const& dbTable,
    std::function<bool(PublicKey const&)> const& isTrusted)
{
    std::shared_lock const lock{mutex_};
    auto db = dbCon.checkoutDb();

    saveManifests(*db, dbTable, isTrusted, map_, j_);
}
}  // namespace xrpl
