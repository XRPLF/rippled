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
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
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

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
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
// which a PublicKey holds as its validator reference. A key of the key
// algorithm table needs one of `roles` and an algorithm of `enabled`.
std::optional<std::pair<PublicKey, std::shared_ptr<Blob const>>>
manifestKey(Blob field, KeyRole roles, EnabledAlgorithms enabled)
{
    auto const slice = makeSlice(field);
    if (pq::isInlineKey(slice))
    {
        auto const reference = pq::makeValidatorReference(slice);
        return std::make_pair(
            PublicKey(makeSlice(reference)), std::make_shared<Blob const>(std::move(field)));
    }
    // A uov reference is not a row of the table.
    if (!isKeyAllowed(slice, roles, enabled) && publicKeyType(slice) != KeyType::UOV)
        return std::nullopt;
    return std::make_pair(PublicKey(slice), std::shared_ptr<Blob const>());
}

/**
 * Whether an STObject can be built from `slice` and `format` applied to it without throwing. That
 * holds when each field is one `format` names, encoded as SerialIter reads it, appears once and
 * fits within `slice`; every required field is present; and no SoeDefault field holds its default.
 * Building the object to find out costs an exception and a log line for each run of bytes a peer
 * sends that is not a manifest.
 *
 * @param slice The serialized object, no larger than kMaxManifestBytes.
 * @param format The template. Its fields must be UINT16, UINT32 or VL.
 * @return true if the object can be built and the template applied.
 */
bool
fitsTemplate(Slice const slice, SOTemplate const& format)
{
    // The largest manifest of this build has a uov key form, which is larger than a manifest of
    // the key algorithm table.
    static_assert(kMaxManifestBytes >= maxManifestBytes(EnabledAlgorithms::compiled()));
    XRPL_ASSERT(
        slice.size() <= kMaxManifestBytes, "xrpl::fitsTemplate : no larger than a manifest");

    static constexpr std::size_t kMaxFields{16};
    if (format.size() > kMaxFields)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::fitsTemplate : template too large");
        return false;
        // LCOV_EXCL_STOP
    }

    auto seen = std::array<bool, kMaxFields>{};
    std::size_t at{};
    // Every byte is read through this, so `at` never passes the end of `slice`.
    auto const read = [&] -> std::optional<std::uint8_t> {
        if (at == slice.size())
            return std::nullopt;
        return slice[at++];
    };

    while (auto const header = read())
    {
        // The field's type and code, as SerialIter::getFieldID reads them.
        std::int32_t type{*header >> 4};
        std::int32_t code{*header & 15};
        if (type == 0)
        {
            auto const uncommon = read();
            if (!uncommon || *uncommon < 16)
                return false;
            type = *uncommon;
        }
        if (code == 0)
        {
            auto const uncommon = read();
            if (!uncommon || *uncommon < 16)
                return false;
            code = *uncommon;
        }

        auto const entry = std::ranges::find_if(format, [&](SOElement const& e) {
            return e.sField().fieldType == type && e.sField().fieldValue == code;
        });
        if (entry == format.end())
            return false;
        auto const index{static_cast<std::size_t>(std::distance(format.begin(), entry))};
        if (seen[index])
            return false;
        seen[index] = true;

        std::size_t bytes{};
        switch (type)
        {
            case STI_UINT16:
                bytes = 2;
                break;
            case STI_UINT32:
                bytes = 4;
                break;
            case STI_VL: {
                // The length, as SerialIter::getVLDataLength reads it.
                auto const first = read();
                if (!first || *first > Serializer::kMaxValueOfFirstByteFor3ByteHeader)
                    return false;
                if (*first <= Serializer::kMaxValueOfFirstByteFor1ByteHeader)
                {
                    bytes = static_cast<std::size_t>(Serializer::decodeVLLength(std::byte{*first}));
                    break;
                }
                auto const second = read();
                if (!second)
                    return false;
                if (*first <= Serializer::kMaxValueOfFirstByteFor2ByteHeader)
                {
                    bytes = static_cast<std::size_t>(
                        Serializer::decodeVLLength(std::byte{*first}, std::byte{*second}));
                    break;
                }
                // A uov key form takes a 3-byte header. Serializer::decodeVLLength throws for
                // a length the encoder does not write. Such a length is larger than a manifest,
                // so it is computed here and refused below.
                auto const third = read();
                if (!third)
                    return false;
                bytes = static_cast<std::size_t>(Serializer::kMinValueOfLengthFor3ByteHeader) +
                    ((static_cast<std::size_t>(*first) -
                      Serializer::kMinValueOfFirstByteFor3ByteHeader) *
                     65536) +
                    (static_cast<std::size_t>(*second) * 256) + *third;
                break;
            }
            default:
                // LCOV_EXCL_START
                UNREACHABLE("xrpl::fitsTemplate : unsupported field type");
                return false;
                // LCOV_EXCL_STOP
        }
        if (slice.size() - at < bytes)
            return false;

        // A number is its default when zero, a VL when empty.
        auto const value = std::span{slice.begin() + at, bytes};
        bool const isDefault = type == STI_VL
            ? value.empty()
            : std::ranges::all_of(value, [](std::uint8_t b) { return b == 0; });
        if (isDefault && entry->style() == SoeDefault)
            return false;
        at += bytes;
    }

    return std::ranges::none_of(std::views::zip(format, seen), [](auto const& field) {
        auto const& [entry, present] = field;
        return !present && entry.style() == SoeRequired;
    });
}

}  // namespace

std::optional<Manifest>
deserializeManifest(Slice s, beast::Journal journal, std::size_t maxBytes)
{
    if (s.empty())
        return std::nullopt;

    // A manifest is parsed with no ledger, so no amendment is read here.
    auto const enabled = EnabledAlgorithms::compiled();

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
        // Bytes that are not a manifest are refused here, without the exception and log line
        // building their STObject would cost.
        if (!fitsTemplate(s, kManifestFormat))
            return std::nullopt;

        SerialIter sit{s};
        STObject st{sit, sfGeneric};

        st.applyTemplate(kManifestFormat);

        // We only understand "version 0" manifests at this time:
        if (st.isFieldPresent(sfVersion) && st.getFieldU16(sfVersion) != 0)
            return std::nullopt;

        auto const master = manifestKey(
            st.getFieldVL(sfPublicKey), KeyRole::ValidatorMaster | KeyRole::PublisherKey, enabled);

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

            auto const signing = manifestKey(
                st.getFieldVL(sfSigningPubKey),
                KeyRole::ValidatorSigning | KeyRole::PublisherKey,
                enabled);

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
manifestKeysEnabled(Manifest const& m, bool uovEnabled)
{
    if (m.masterKeyForm ? !uovEnabled : !enabledPublicKeyType(m.masterKey.slice()))
        return false;

    if (!m.signingKey)
        return true;

    if (m.signingKeyForm)
        return uovEnabled;

    return !m.masterKeyForm && enabledPublicKeyType(m.signingKey->slice());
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
    return manifestKeysEnabled(m, pq::isEnabled(rules));
}

std::size_t
maxManifestBytes(Rules const& rules)
{
    return pq::isEnabled(rules) ? kMaxManifestBytes : kMaxClassicalManifestBytes;
}

template <class Stream>
Stream&
logMftAct(
    Stream& s,
    std::string const& action,
    PublicKey const& pk,
    std::uint32_t seq,
    std::string_view extra = {})
{
    s << "Manifest: " << action << ";Pk: " << toBase58(TokenType::NodePublic, pk) << ";Seq: " << seq
      << ";" << extra;
    return s;
}

template <class Stream>
Stream&
logMftAct(
    Stream& s,
    std::string const& action,
    PublicKey const& pk,
    std::uint32_t seq,
    std::uint32_t oldSeq,
    std::string_view extra = {})
{
    s << "Manifest: " << action << ";Pk: " << toBase58(TokenType::NodePublic, pk) << ";Seq: " << seq
      << ";OldSeq: " << oldSeq << ";" << extra;
    return s;
}

std::string
ManifestCache::tierCounts(std::unique_lock<std::shared_mutex> const& lock) const
{
    XRPL_ASSERT(
        lock.owns_lock() && lock.mutex() == &mutex_, "xrpl::ManifestCache::tierCounts : locked");
    return "Live: " + std::to_string(liveUntrustedCount_) + "/" +
        std::to_string(maxUntrustedCount_) +
        ";Probation: " + std::to_string(probationOrder_.size()) + "/" +
        std::to_string(maxProbationCount()) + ";";
}

std::uint32_t
ManifestCache::cachedSeq(PublicKey const& pk, std::unique_lock<std::shared_mutex> const& lock) const
{
    XRPL_ASSERT(
        lock.owns_lock() && lock.mutex() == &mutex_, "xrpl::ManifestCache::cachedSeq : locked");
    auto const iter = map_.find(pk);
    return iter == map_.end() ? 0 : iter->second.sequence;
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

                if (key && key->size() == 32)
                {
                    return ValidatorToken{
                        .manifest = m.asString(),
                        .validationSecret = makeSlice(*key),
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

std::size_t
ManifestCache::untrustedKeyCount() const
{
    std::shared_lock const lock{mutex_};
    return untrustedKeys_.size();
}

std::size_t
ManifestCache::uncappedKeyCount() const
{
    std::shared_lock const lock{mutex_};
    return map_.size() - untrustedKeys_.size();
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

    auto const now = clock_.now();

    // Check the manifest against the conditions that do not require a
    // `unique_lock` (write lock) on the `mutex_`.
    auto const prewriteCheck =
        [this, &m, &checkSignature, &signingKeyExpanded, &masterKeyExpanded, uncapped, now](
            auto const& iter, auto const& lock) -> std::optional<ManifestDisposition> {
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

        // At the probation cap, a new capped key must have validated recently.
        // Checked before the signature so a flood costs a lookup per key.
        if (iter == map_.end() && !uncapped && probationOrder_.size() >= maxProbationCount() &&
            !(m.signingKey && recentlyValidated(*m.signingKey, now)))
        {
            if (auto stream = j_.debug())
                logMftAct(stream, "Refused", m.masterKey, m.sequence);
            return ManifestDisposition::UntrustedCapacity;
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

    bool firstSight = false;
    {
        std::shared_lock const sl{mutex_};
        auto const iter = map_.find(m.masterKey);

        if (auto d = prewriteCheck(iter, sl); d.has_value())
            return *d;

        firstSight = iter == map_.end();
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

    // Liveness evidence for a brand-new capped key, gathered while no cache
    // lock is held.
    bool const validatedRecently = !uncapped && firstSight && !m.revoked() && m.signingKey &&
        recentlyValidated(*m.signingKey, now);

    std::unique_lock const sl{mutex_};
    auto const iter = map_.find(m.masterKey);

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
        // Capped keys enter probation unless a recent validation from the
        // signing key earns a live slot. Uncapped keys (listed, configured,
        // or DB-loaded) have no tier.
        std::optional<UntrustedTier> tier;
        if (!uncapped)
        {
            tier = UntrustedTier::Probation;
            if (validatedRecently && liveSlotAvailable(now, sl))
                tier = UntrustedTier::Live;
        }

        if (!revoked)
        {
            signingToMasterKeys_.emplace(
                *m.signingKey, m.masterKey);  // NOLINT(bugprone-unchecked-optional-access)
                                              // non-revoked manifest always has signingKey
        }

        auto const masterKey = m.masterKey;

        if (tier)
        {
            auto const [ut, inserted] = untrustedKeys_.try_emplace(masterKey, *tier, now);
            XRPL_ASSERT(inserted, "xrpl::ManifestCache::applyManifest : new untrusted key");
            if (*tier == UntrustedTier::Live)
            {
                ++liveUntrustedCount_;
            }
            else
            {
                ut->second.lruPos = probationOrder_.insert(probationOrder_.end(), masterKey);
                trimProbation(sl);
            }
        }

        if (auto stream = j_.info())
        {
            logMftAct(
                stream,
                tier == UntrustedTier::Probation ? "AcceptedProbation" : "AcceptedNew",
                masterKey,
                m.sequence,
                tierCounts(sl));
        }

        if (expanded)
            expandedKeys_[masterKey] = expanded;
        if (expandedMaster)
            expandedMasterKeys_[masterKey] = expandedMaster;

        map_.emplace(masterKey, std::move(m));

        if (tier == UntrustedTier::Probation)
            return ManifestDisposition::AcceptedProbation;

        // Something has changed. Keep track of it.
        seq_++;

        return ManifestDisposition::Accepted;
    }

    // If this key had a tier but now arrives uncapped, free its slot without
    // waiting for promoteToTrusted.
    auto ut = untrustedKeys_.find(m.masterKey);
    if (uncapped && ut != untrustedKeys_.end())
    {
        eraseUntrusted(ut);
        ut = untrustedKeys_.end();
    }

    // An update to a tiered key inside the minimum interval is stored but not
    // relayed; revocations, uncapped manifests and untiered keys are exempt.
    bool const throttle = ut != untrustedKeys_.end() && !revoked &&
        now - ut->second.lastAccepted < kUntrustedUpdateMinInterval;

    // An ephemeral key was revoked and superseded by a new key. This is
    // expected, but should happen infrequently.
    if (throttle)
    {
        ++throttledTotal_;
        if (auto stream = j_.debug())
        {
            logMftAct(
                stream,
                "UntrustedThrottled",
                m.masterKey,
                m.sequence,
                iter->second.sequence,
                tierCounts(sl) + "Throttled: " + std::to_string(throttledTotal_) + ";");
        }
    }
    else if (auto stream = j_.info())
    {
        bool const probation =
            ut != untrustedKeys_.end() && ut->second.tier == UntrustedTier::Probation;
        logMftAct(
            stream,
            probation ? "AcceptedUpdateProbation" : "AcceptedUpdate",
            m.masterKey,
            m.sequence,
            iter->second.sequence,
            tierCounts(sl));
    }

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

    if (ut != untrustedKeys_.end())
    {
        auto& state = ut->second;

        // Probation order is refreshed by validation only, so an update
        // cannot keep an unvalidated key ahead of older honest ones.
        if (state.tier == UntrustedTier::Probation)
        {
            if (!throttle)
                state.lastAccepted = now;
            return throttle ? ManifestDisposition::UntrustedThrottled
                            : ManifestDisposition::AcceptedProbation;
        }

        // Live: the throttled copy is served to new peers (seq_ bumps) and
        // relayed by noteKeyUse once the interval has passed.
        if (throttle)
        {
            state.relayPending = true;
            seq_++;
            return ManifestDisposition::UntrustedThrottled;
        }
        state.lastAccepted = now;
        state.relayPending = false;
    }

    // Something has changed. Keep track of it.
    seq_++;

    return ManifestDisposition::Accepted;
}

std::optional<std::string>
ManifestCache::noteKeyUse(PublicKey const& signingKey)
{
    auto const now = clock_.now();
    auto const nowRep = now.time_since_epoch().count();

    // A live key's held-back update is relayed once the interval has passed.
    // Both fields are written only under the unique lock.
    auto const relayDue = [now](UntrustedKeyState const& state) {
        return state.relayPending && now - state.lastAccepted >= kUntrustedUpdateMinInterval;
    };

    bool unknown = false;
    {
        std::shared_lock const sl{mutex_};
        auto const sm = signingToMasterKeys_.find(signingKey);
        if (sm == signingToMasterKeys_.end())
        {
            unknown = true;
        }
        else
        {
            auto const ut = untrustedKeys_.find(sm->second);
            if (ut == untrustedKeys_.end())
                return std::nullopt;

            if (ut->second.tier == UntrustedTier::Live)
            {
                ut->second.lastUse.store(nowRep, std::memory_order_relaxed);
                if (!relayDue(ut->second))
                    return std::nullopt;
            }
            else
            {
                // Take the write lock only when it can do something: promote
                // into a free slot, run a due sweep, or refresh this key's
                // position in probationOrder_, at most once per interval.
                // Otherwise a full live tier would cost one write lock per
                // validation from every probation key.
                ut->second.lastUse.store(nowRep, std::memory_order_relaxed);
                bool const slotFree = liveUntrustedCount_ < maxUntrustedCount_;
                bool const sweepDue =
                    !lastSweep_ || now - *lastSweep_ >= kUntrustedSweepMinInterval;
                // Timed from when the key was last placed, not from its
                // previous validation: an active validator's previous
                // validation is always more recent than the interval.
                bool const refreshDue = now - ut->second.lastPlaced >= kUntrustedSweepMinInterval;
                if (!slotFree && !sweepDue && !refreshDue)
                    return std::nullopt;
            }
        }
    }

    // No manifest cached for this signer: remember it so the manifest is
    // admitted live when it arrives. Taken with no cache lock held.
    if (unknown)
    {
        noteUnknownSigner(signingKey, now);
        return std::nullopt;
    }

    // Promote or release a relay under the write lock, re-checking the state
    // since another thread may have changed it meanwhile.
    std::unique_lock const sl{mutex_};
    auto const sm = signingToMasterKeys_.find(signingKey);
    if (sm == signingToMasterKeys_.end())
        return std::nullopt;

    auto const ut = untrustedKeys_.find(sm->second);
    if (ut == untrustedKeys_.end())
        return std::nullopt;

    auto& state = ut->second;
    state.lastUse.store(nowRep, std::memory_order_relaxed);

    if (state.tier == UntrustedTier::Live)
    {
        if (!relayDue(state))
            return std::nullopt;

        auto const iter = map_.find(sm->second);
        XRPL_ASSERT(iter != map_.end(), "xrpl::ManifestCache::noteKeyUse : live key is cached");

        state.relayPending = false;
        state.lastAccepted = now;
        ++deferredRelayTotal_;

        if (auto stream = j_.info())
        {
            logMftAct(
                stream,
                "RelayReleased",
                sm->second,
                iter->second.sequence,
                tierCounts(sl) + "RelayReleased: " + std::to_string(deferredRelayTotal_) + ";");
        }

        return iter->second.serialized;
    }

    // Unlink first: a sweep may demote into a full probation tier and evict
    // its front, which must not be this key.
    probationOrder_.erase(state.lruPos);

    if (!liveSlotAvailable(now, sl))
    {
        state.lruPos = probationOrder_.insert(probationOrder_.end(), sm->second);
        state.lastPlaced = now;
        trimProbation(sl);
        return std::nullopt;
    }

    // The promotion relay starts the per-key relay interval.
    state.tier = UntrustedTier::Live;
    state.relayPending = false;
    state.lastAccepted = now;
    ++liveUntrustedCount_;
    ++promotedTotal_;

    auto const iter = map_.find(sm->second);
    XRPL_ASSERT(iter != map_.end(), "xrpl::ManifestCache::noteKeyUse : tiered key is cached");

    if (auto stream = j_.info())
    {
        logMftAct(
            stream,
            "Promoted",
            sm->second,
            iter->second.sequence,
            tierCounts(sl) + "Promoted: " + std::to_string(promotedTotal_) + ";");
    }

    // Something has changed. Keep track of it.
    seq_++;

    return iter->second.serialized;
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
    // never tracked. Not re-added on de-listing, so list/de-list cannot grow
    // the count.
    std::unique_lock const sl{mutex_};
    // Keep the expansion only if the manifest did not change meanwhile.
    if (auto const iter = map_.find(pk);
        expanded && iter != map_.end() && iter->second.signingKeyForm == form)
        expandedKeys_[pk] = expanded;
    if (expandedMaster && map_.contains(pk))
        expandedMasterKeys_[pk] = expandedMaster;

    auto const ut = untrustedKeys_.find(pk);
    if (ut == untrustedKeys_.end())
        return;

    eraseUntrusted(ut);

    // The key now goes out as trusted (a probation key was withheld).
    seq_++;
}

void
ManifestCache::releaseExpandedKey(PublicKey const& pk)
{
    std::unique_lock const sl{mutex_};
    expandedKeys_.erase(pk);
    expandedMasterKeys_.erase(pk);
}

bool
ManifestCache::recentlyValidated(PublicKey const& signingKey, Stopwatch::time_point now) const
{
    std::scoped_lock const lock{recentMutex_};
    auto const it = recentValidators_.find(signingKey);
    return it != recentValidators_.end() && now - it->second.seen < kLivenessWindow;
}

void
ManifestCache::noteUnknownSigner(PublicKey const& signingKey, Stopwatch::time_point now)
{
    std::scoped_lock const lock{recentMutex_};

    if (auto const it = recentValidators_.find(signingKey); it != recentValidators_.end())
    {
        it->second.seen = now;
        recentOrder_.splice(recentOrder_.end(), recentOrder_, it->second.lruPos);
        return;
    }

    if (recentValidators_.size() >= maxRecentValidators())
    {
        recentValidators_.erase(recentOrder_.front());
        recentOrder_.pop_front();
    }

    auto const pos = recentOrder_.insert(recentOrder_.end(), signingKey);
    recentValidators_.emplace(signingKey, RecentValidator{.seen = now, .lruPos = pos});
}

void
ManifestCache::eraseManifest(PublicKey const& masterKey)
{
    auto const iter = map_.find(masterKey);
    if (iter == map_.end())
        return;

    if (iter->second.signingKey)
        signingToMasterKeys_.erase(*iter->second.signingKey);

    // A manifest that leaves the cache keeps no expanded uov key.
    expandedKeys_.erase(masterKey);
    expandedMasterKeys_.erase(masterKey);

    map_.erase(iter);
}

void
ManifestCache::eraseUntrusted(HashMap<PublicKey, UntrustedKeyState>::iterator it)
{
    if (it->second.tier == UntrustedTier::Live)
    {
        --liveUntrustedCount_;
    }
    else
    {
        probationOrder_.erase(it->second.lruPos);
    }

    untrustedKeys_.erase(it);
}

void
ManifestCache::trimProbation(std::unique_lock<std::shared_mutex> const& lock)
{
    while (probationOrder_.size() > maxProbationCount())
    {
        auto const masterKey = probationOrder_.front();
        auto const seq = cachedSeq(masterKey, lock);

        eraseManifest(masterKey);
        untrustedKeys_.erase(masterKey);
        probationOrder_.pop_front();
        ++probationEvictedTotal_;

        if (auto stream = j_.debug())
        {
            logMftAct(
                stream,
                "ProbationEvicted",
                masterKey,
                seq,
                tierCounts(lock) + "ProbationEvicted: " + std::to_string(probationEvictedTotal_) +
                    ";");
        }
    }
}

bool
ManifestCache::liveSlotAvailable(
    Stopwatch::time_point now,
    std::unique_lock<std::shared_mutex> const& lock)
{
    // Sweep on the interval even while slots remain.
    bool const swept = !lastSweep_ || now - *lastSweep_ >= kUntrustedSweepMinInterval;
    if (swept)
    {
        lastSweep_ = now;
        sweepLive(now, lock);
    }

    if (liveUntrustedCount_ < maxUntrustedCount_)
        return true;

    // Warn only once per interval so a flood does not fill the log.
    if (auto const n = untrustedRejectCount_.fetch_add(1) + 1; n % kUntrustedRejectCount == 0)
    {
        JLOG(j_.warn()) << "Live untrusted tier full; " << n << " live slots refused so far; "
                        << tierCounts(lock) << (swept ? "" : " sweep deferred");
    }
    return false;
}

void
ManifestCache::sweepLive(Stopwatch::time_point now, std::unique_lock<std::shared_mutex> const& lock)
{
    auto const lastUseOf = [](UntrustedKeyState const& state) {
        return Stopwatch::time_point{
            Stopwatch::duration{state.lastUse.load(std::memory_order_relaxed)}};
    };

    // Collect first: evicting below erases from untrustedKeys_.
    std::vector<std::pair<Stopwatch::time_point, PublicKey>> stale;
    for (auto const& [masterKey, state] : untrustedKeys_)
    {
        if (auto const lastUse = lastUseOf(state);
            state.tier == UntrustedTier::Live && now - lastUse >= kLivenessWindow)
        {
            stale.emplace_back(lastUse, masterKey);
        }
    }

    if (stale.empty())
        return;

    // Demote in lastUse order so a stale key cannot outlive probation keys
    // validated more recently. Attribution stays via getMasterKey.
    //
    // probationOrder_ is sorted by lastUse, so with the stale keys sorted the
    // insertion point only moves forward: one pass over the list places all
    // of them, instead of a scan from the front per key.
    std::ranges::sort(stale, {}, &std::pair<Stopwatch::time_point, PublicKey>::first);
    auto pos = probationOrder_.begin();
    for (auto const& [lastUse, masterKey] : stale)
    {
        auto const ut = untrustedKeys_.find(masterKey);
        XRPL_ASSERT(
            ut != untrustedKeys_.end(), "xrpl::ManifestCache::sweepLive : stale key tracked");
        auto& state = ut->second;

        while (pos != probationOrder_.end() &&
               lastUseOf(untrustedKeys_.find(*pos)->second) <= lastUse)
        {
            ++pos;
        }
        state.tier = UntrustedTier::Probation;
        state.lruPos = probationOrder_.insert(pos, masterKey);
        state.lastPlaced = lastUse;
        --liveUntrustedCount_;
        ++demotedTotal_;
        if (auto stream = j_.debug())
        {
            logMftAct(
                stream,
                "Demoted",
                masterKey,
                cachedSeq(masterKey, lock),
                tierCounts(lock) + "Demoted: " + std::to_string(demotedTotal_) + ";");
        }
    }

    // Trim once all are placed: the oldest keys overall are evicted, the same
    // set as a trim per insert, and the cursor is never invalidated mid-pass.
    trimProbation(lock);

    JLOG(j_.info()) << "Manifest sweep: demoted " << stale.size() << ";" << tierCounts(lock)
                    << "Totals: promoted " << promotedTotal_ << ", demoted " << demotedTotal_
                    << ", probationEvicted " << probationEvictedTotal_ << ", throttled "
                    << throttledTotal_ << ", relayReleased " << deferredRelayTotal_;
    seq_++;
}

void
ManifestCache::load(DatabaseCon& dbCon, std::string const& dbTable)
{
    auto db = dbCon.checkoutDb();
    xrpl::getManifests(*db, dbTable, *this, j_);
}

bool
ManifestCache::load(
    DatabaseCon& dbCon,
    std::string const& dbTable,
    std::string const& configManifest,
    std::vector<std::string> const& configRevocation)
{
    load(dbCon, dbTable);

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
    std::function<bool(PublicKey const&)> const& shouldSave)
{
    std::shared_lock const lock{mutex_};
    auto db = dbCon.checkoutDb();

    saveManifests(*db, dbTable, shouldSave, map_, j_);
}
}  // namespace xrpl
