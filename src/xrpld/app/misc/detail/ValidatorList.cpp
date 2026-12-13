#include <xrpld/app/misc/ValidatorList.h>

#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/overlay/Peer.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <boost/regex/v5/regex.hpp>
#include <boost/regex/v5/regex_match.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

// Whether `sig` is a publisher's signature of a list's decoded blob `data` by its signing key,
// which verifies by its key form `form` when it is a uov key.
bool
listSignatureValid(
    PublicKey const& signingKey,
    std::shared_ptr<Blob const> const& form,
    Slice const& data,
    Slice const& sig)
{
    if (form)
        return pq::verify(makeSlice(*form), data, sig);
    return xrpl::verify(signingKey, data, sig);
}

// Replaces `list` with the sorted validator keys of a list's `validators` array and appends their
// manifests to `manifests`. A key or a manifest whose key types the amendments do not accept is
// left out: a Dilithium key waits for featureQuantum, a uov reference for featureQuantumUOV and a
// P-256 key for `passkey` (featurePasskey). A manifest over the bound of a listed manifest is left
// out too.
// A Falcon key waits for featureQuantumFalcon.
// A SHRINCS key waits for featureQuantumShrincs.
// A SLH-DSA key waits for featureQuantumSphincs.
void
parseListEntries(
    json::Value const& validators,
    bool quantum,
    bool uov,
    bool falcon,
    bool shrincs,
    bool sphincs,
    bool passkey,
    std::vector<PublicKey>& list,
    std::vector<std::string>& manifests,
    beast::Journal j)
{
    list.clear();
    list.reserve(validators.size());
    for (auto const& val : validators)
    {
        if (val.isObject() && val.isMember(jss::validation_public_key) &&
            val[jss::validation_public_key].isString())
        {
            std::optional<Blob> const ret = strUnHex(val[jss::validation_public_key].asString());

            if (!ret ||
                !(validatorMasterKeyEnabled(
                      makeSlice(*ret), quantum, uov, falcon, shrincs, sphincs) ||
                  (passkey && publicKeyType(makeSlice(*ret)) == KeyType::P256)))
            {
                JLOG(j.error()) << "Invalid node identity: "
                                << val[jss::validation_public_key].asString();
            }
            else
            {
                list.emplace_back(Slice{ret->data(), ret->size()});
            }

            if (val.isMember(jss::manifest) && val[jss::manifest].isString())
            {
                auto const valManifest = val[jss::manifest].asString();
                auto const mo = deserializeManifest(
                    base64Decode(valManifest),
                    j,
                    maxListedValidatorManifestBytes(quantum, falcon, shrincs, sphincs));
                if (!mo)
                {
                    JLOG(j.warn()) << "Invalid validator manifest in list: " << valManifest;
                }
                else if (manifestKeysEnabled(*mo, quantum, uov, falcon, shrincs, sphincs))
                {
                    manifests.push_back(valManifest);
                }
            }
        }
    }

    // Standardize the list order by sorting
    std::sort(list.begin(), list.end());  // NOLINT(modernize-use-ranges)
}

}  // namespace

std::string
to_string(ListDisposition disposition)
{
    switch (disposition)
    {
        case ListDisposition::Accepted:
            return "accepted";
        case ListDisposition::Expired:
            return "expired";
        case ListDisposition::SameSequence:
            return "same_sequence";
        case ListDisposition::Pending:
            return "pending";
        case ListDisposition::KnownSequence:
            return "known_sequence";
        case ListDisposition::UnsupportedVersion:
            return "unsupported_version";
        case ListDisposition::Untrusted:
            return "untrusted";
        case ListDisposition::Stale:
            return "stale";
        case ListDisposition::Kept:
            return "kept";
        case ListDisposition::Invalid:
            return "invalid";
    }
    return "unknown";
}

ValidatorList::PublisherListStats::PublisherListStats(ListDisposition d)
{
    ++dispositions[d];
}

ValidatorList::PublisherListStats::PublisherListStats(
    ListDisposition d,
    PublicKey key,
    PublisherStatus stat,
    std::size_t seq)
    : publisherKey(key), status(stat), sequence(seq)
{
    ++dispositions[d];
}

ListDisposition
ValidatorList::PublisherListStats::bestDisposition() const
{
    return dispositions.empty() ? ListDisposition::Invalid : dispositions.begin()->first;
}

ListDisposition
ValidatorList::PublisherListStats::worstDisposition() const
{
    return dispositions.empty() ? ListDisposition::Invalid : dispositions.rbegin()->first;
}

void
ValidatorList::PublisherListStats::mergeDispositions(PublisherListStats const& src)
{
    for (auto const& [disp, count] : src.dispositions)
    {
        dispositions[disp] += count;
    }
}

ValidatorList::MessageWithHash::MessageWithHash(
    std::shared_ptr<Message> const& message,
    UInt256 hash,
    std::size_t num)
    : message(message), hash(hash), numVLs(num)
{
}

std::string const ValidatorList::kFilePrefix = "cache.";

ValidatorList::ValidatorList(
    ManifestCache& validatorManifests,
    ManifestCache& publisherManifests,
    TimeKeeper& timeKeeper,
    std::string const& databasePath,
    beast::Journal j,
    std::optional<std::size_t> minimumQuorum)
    : validatorManifests_(validatorManifests)
    , publisherManifests_(publisherManifests)
    , timeKeeper_(timeKeeper)
    , dataPath_(databasePath)
    , j_(j)
    , quorum_(minimumQuorum.value_or(1))  // Genesis ledger quorum
    , minimumQuorum_(minimumQuorum)

{
}

bool
ValidatorList::load(
    std::optional<PublicKey> const& localSigningKey,
    std::vector<std::string> const& configKeys,
    std::vector<std::string> const& publisherKeys,
    std::optional<std::size_t> listThreshold)
{
    static boost::regex const kRE(
        "[[:space:]]*"       // skip leading whitespace
        "([[:alnum:]]+)"     // node identity
        "(?:"                // begin optional comment block
        "[[:space:]]+"       // (skip all leading whitespace)
        "(?:"                // begin optional comment
        "(.*[^[:space:]]+)"  // the comment
        "[[:space:]]*"       // (skip all trailing whitespace)
        ")?"                 // end optional comment
        ")?"                 // end optional comment block
    );

    std::scoped_lock const lock{mutex_};

    JLOG(j_.debug()) << "Loading configured trusted validator list publisher keys";

    std::size_t count = 0;
    for (auto const& key : publisherKeys)
    {
        JLOG(j_.trace()) << "Processing '" << key << "'";

        auto const ret = strUnHex(key);

        // A publisher key is classical, Dilithium or, for a uov master, its 0xF2 reference.
        // A Falcon key too, and a SHRINCS key and a SLH-DSA key.
        if (!ret || !validatorMasterKeyEnabled(makeSlice(*ret), true, true, true, true, true))
        {
            JLOG(j_.error()) << "Invalid validator list publisher key: " << key;
            return false;
        }

        auto const id = PublicKey(makeSlice(*ret));
        auto status = PublisherStatus::Unavailable;

        if (publisherManifests_.revoked(id))
        {
            JLOG(j_.warn()) << "Configured validator list publisher key is revoked: " << key;
            status = PublisherStatus::Revoked;
        }

        if (publisherLists_.contains(id))
        {
            JLOG(j_.warn()) << "Duplicate validator list publisher key: " << key;
            continue;
        }

        publisherLists_[id].status = status;
        ++count;
    }

    if (listThreshold)
    {
        listThreshold_ = *listThreshold;
        // This should be enforced by Config class
        XRPL_ASSERT(
            listThreshold_ > 0 && listThreshold_ <= publisherLists_.size(),
            "xrpl::ValidatorList::load : list threshold inside range");
        JLOG(j_.debug()) << "Validator list threshold set in configuration to " << listThreshold_;
    }
    else
    {
        // Want truncated result when dividing an odd integer
        listThreshold_ = (publisherLists_.size() < 3) ? 1  //
                                                      : (publisherLists_.size() / 2) + 1;
        JLOG(j_.debug()) << "Validator list threshold computed as " << listThreshold_;
    }

    JLOG(j_.debug()) << "Loaded " << count << " keys";

    if (localSigningKey)
        localPubKey_ = validatorManifests_.getMasterKey(*localSigningKey);

    // Treat local validator key as though it was listed in the config
    if (localPubKey_)
    {
        // The local validator must meet listThreshold_ so the validator does
        // not ignore itself.
        auto const [_, inserted] = keyListings_.insert({*localPubKey_, listThreshold_});
        if (inserted)
        {
            JLOG(j_.debug()) << "Added own master key " << toNodePublicText(*localPubKey_);
        }
    }

    JLOG(j_.debug()) << "Loading configured validator keys";

    count = 0;
    for (auto const& n : configKeys)
    {
        JLOG(j_.trace()) << "Processing '" << n << "'";

        boost::smatch match;

        if (!boost::regex_match(n, match, kRE))
        {
            JLOG(j_.error()) << "Malformed entry: '" << n << "'";
            return false;
        }

        auto const id = parseNodePublicText(match[1].str());

        if (!id)
        {
            JLOG(j_.error()) << "Invalid node identity: " << match[1];
            return false;
        }

        // Skip local key which was already added
        if (*id == localPubKey_ || *id == localSigningKey)
            continue;

        auto const ret = keyListings_.insert({*id, listThreshold_});
        if (!ret.second)
        {
            JLOG(j_.warn()) << "Duplicate node identity: " << match[1];
            continue;
        }
        localPublisherList_.list.emplace_back(*id);
        ++count;
    }

    // Config listed keys never expire
    // set the expiration time for the newly created publisher list
    // exactly once
    if (count > 0)
        localPublisherList_.validUntil = TimeKeeper::time_point::max();

    JLOG(j_.debug()) << "Loaded " << count << " entries";

    return true;
}

std::filesystem::path
ValidatorList::getCacheFileName(ValidatorList::ScopedLock const&, PublicKey const& pubKey) const
{
    // A 33-byte key (secp256k1, ed25519) keeps the hex name it had before Dilithium, so an
    // existing cache still loads after an upgrade and after a downgrade.
    constexpr std::size_t kLegacyKeySize = 33;
    if (pubKey.size() <= kLegacyKeySize)
        return dataPath_ / (kFilePrefix + strHex(pubKey));

    // A longer key is hashed: a 1312-byte Dilithium key is 2624 hex characters, past
    // filesystem name limits.
    Sha256Hasher h;
    h(pubKey.data(), pubKey.size());
    auto const hash = Sha256Hasher::result_type(h);

    return dataPath_ / (kFilePrefix + strHex(hash));
}

// static
json::Value
ValidatorList::buildFileData(
    std::string const& pubKey,
    ValidatorList::PublisherListCollection const& pubCollection,
    beast::Journal j)
{
    return buildFileData(pubKey, pubCollection, {}, j);
}

// static
json::Value
ValidatorList::buildFileData(
    std::string const& pubKey,
    ValidatorList::PublisherListCollection const& pubCollection,
    std::optional<std::uint32_t> forceVersion,
    beast::Journal j)
{
    json::Value value(json::ValueType::Object);

    XRPL_ASSERT(
        pubCollection.rawVersion == 2 || pubCollection.remaining.empty(),
        "xrpl::ValidatorList::buildFileData : valid publisher list input");
    auto const effectiveVersion = forceVersion ? *forceVersion : pubCollection.rawVersion;

    value[jss::manifest] = pubCollection.rawManifest;
    value[jss::version] = effectiveVersion;
    value[jss::public_key] = pubKey;

    switch (effectiveVersion)
    {
        case 1: {
            auto const& current = pubCollection.current;
            value[jss::blob] = current.rawBlob;
            value[jss::signature] = current.rawSignature;
            // This is only possible if "downgrading" a v2 UNL to v1, for
            // example for the /vl/ endpoint.
            if (current.rawManifest && *current.rawManifest != pubCollection.rawManifest)
                value[jss::manifest] = *current.rawManifest;
            break;
        }
        case 2: {
            json::Value blobs(json::ValueType::Array);

            auto const add =
                [&blobs, &outerManifest = pubCollection.rawManifest](PublisherList const& pubList) {
                    auto& blob = blobs.append(json::ValueType::Object);
                    blob[jss::blob] = pubList.rawBlob;
                    blob[jss::signature] = pubList.rawSignature;
                    if (pubList.rawManifest && *pubList.rawManifest != outerManifest)
                        blob[jss::manifest] = *pubList.rawManifest;
                };

            add(pubCollection.current);
            for (auto const& [_, pending] : pubCollection.remaining)
            {
                (void)_;
                add(pending);
            }

            value[jss::blobs_v2] = std::move(blobs);
            break;
        }
        default:
            JLOG(j.trace()) << "Invalid VL version provided: " << effectiveVersion;
            value = json::ValueType::Null;
    }

    return value;
}

void
ValidatorList::cacheValidatorFile(ValidatorList::ScopedLock const& lock, PublicKey const& pubKey)
    const
{
    if (dataPath_.empty())
        return;

    std::filesystem::path const filename = getCacheFileName(lock, pubKey);

    std::error_code ec;

    json::Value value = buildFileData(strHex(pubKey), publisherLists_.at(pubKey), j_);
    // xrpld should be the only process writing to this file, so
    // if it ever needs to be read, it is not expected to change externally, so
    // delay the refresh as long as possible: 24 hours. (See also
    // `ValidatorSite::missingSite()`)
    value[jss::refresh_interval] = 24 * 60;

    writeFileContents(ec, filename, value.toStyledString());

    if (ec)
    {
        // Log and ignore any file I/O exceptions
        JLOG(j_.error()) << "Problem writing " << filename << " " << ec.value() << ": "
                         << ec.message();
    }
}

// static
std::vector<ValidatorBlobInfo>
ValidatorList::parseBlobs(std::uint32_t version, json::Value const& body)
{
    std::vector<ValidatorBlobInfo> result;
    switch (version)
    {
        case 1: {
            if (!body.isMember(jss::blob) || !body[jss::blob].isString() ||
                !body.isMember(jss::signature) || !body[jss::signature].isString() ||
                // If the v2 field is present, the VL is malformed
                body.isMember(jss::blobs_v2))
                return {};
            ValidatorBlobInfo& info = result.emplace_back();
            info.blob = body[jss::blob].asString();
            info.signature = body[jss::signature].asString();
            XRPL_ASSERT(
                result.size() == 1, "xrpl::ValidatorList::parseBlobs : single element result");
            return result;
        }
            // Treat unknown versions as if they're the latest version. This
            // will likely break a bunch of unit tests each time we introduce a
            // new version, so don't do it casually. Note that the version is
            // validated elsewhere.
        case 2:
        default: {
            if (!body.isMember(jss::blobs_v2) || !body[jss::blobs_v2].isArray() ||
                body[jss::blobs_v2].size() > kMaxSupportedBlobs ||
                // If any of the v1 fields are present, the VL is malformed
                body.isMember(jss::blob) || body.isMember(jss::signature))
                return {};
            auto const& blobs = body[jss::blobs_v2];
            result.reserve(blobs.size());
            for (auto const& blobInfo : blobs)
            {
                if (!blobInfo.isObject() || !blobInfo.isMember(jss::signature) ||
                    !blobInfo[jss::signature].isString() || !blobInfo.isMember(jss::blob) ||
                    !blobInfo[jss::blob].isString())
                    return {};
                ValidatorBlobInfo& info = result.emplace_back();
                info.blob = blobInfo[jss::blob].asString();
                info.signature = blobInfo[jss::signature].asString();
                if (blobInfo.isMember(jss::manifest))
                {
                    if (!blobInfo[jss::manifest].isString())
                        return {};
                    info.manifest = blobInfo[jss::manifest].asString();
                }
            }
            XRPL_ASSERT(
                result.size() == blobs.size(),
                "xrpl::ValidatorList::parseBlobs(version, Jason::Value) : "
                "result size matches");
            return result;
        }
    }
}

// static
std::vector<ValidatorBlobInfo>
ValidatorList::parseBlobs(protocol::TMValidatorListCollection const& body)
{
    if (body.blobs_size() > kMaxSupportedBlobs)
        return {};
    std::vector<ValidatorBlobInfo> result;
    result.reserve(body.blobs_size());
    for (auto const& blob : body.blobs())
    {
        ValidatorBlobInfo& info = result.emplace_back();
        info.blob = blob.blob();
        info.signature = blob.signature();
        if (blob.has_manifest())
        {
            info.manifest = blob.manifest();
        }
    }
    XRPL_ASSERT(
        result.size() == body.blobs_size(),
        "xrpl::ValidatorList::parseBlobs(TMValidatorListCollection) : result size "
        "match");
    return result;
}

std::size_t
splitMessageParts(
    std::vector<ValidatorList::MessageWithHash>& messages,
    protocol::TMValidatorListCollection const& largeMsg,
    std::size_t maxSize,
    std::size_t begin,
    std::size_t end);

std::size_t
splitMessage(
    std::vector<ValidatorList::MessageWithHash>& messages,
    protocol::TMValidatorListCollection const& largeMsg,
    std::size_t maxSize,
    std::size_t begin = 0,
    std::size_t end = 0)
{
    if (begin == 0 && end == 0)
        end = largeMsg.blobs_size();
    XRPL_ASSERT(begin < end, "xrpl::splitMessage : valid inputs");
    if (end <= begin)
        return 0;

    auto const mid = (begin + end) / 2;
    // The parts function will do range checking
    // Use two separate calls to ensure deterministic order
    auto const result = splitMessageParts(messages, largeMsg, maxSize, begin, mid);
    return result + splitMessageParts(messages, largeMsg, maxSize, mid, end);
}

std::size_t
splitMessageParts(
    std::vector<ValidatorList::MessageWithHash>& messages,
    protocol::TMValidatorListCollection const& largeMsg,
    std::size_t maxSize,
    std::size_t begin,
    std::size_t end)
{
    if (end <= begin)
        return 0;

    std::optional<protocol::TMValidatorListCollection> smallMsg;
    smallMsg.emplace();
    smallMsg->set_version(largeMsg.version());
    smallMsg->set_manifest(largeMsg.manifest());

    for (std::size_t i = begin; i < end; ++i)
    {
        *smallMsg->add_blobs() = largeMsg.blobs(i);
    }

    auto const size = Message::totalSize(*smallMsg);

    // Split until each message fits, but a single blob can't be split any
    // further, so stop recursing at that point regardless of maxSize.
    if (size > maxSize && end - begin > 1)
    {
        // free up the message space
        smallMsg.reset();
        return splitMessage(messages, largeMsg, maxSize, begin, end);
    }

    // An unsplittable blob is still bounded by the protocol limit: peers drop
    // messages exceeding it on receipt, so don't waste the bandwidth. maxSize
    // only ever tightens this (it defaults to kMaximumMessageSize), so a blob
    // reaching here can exceed maxSize but never the protocol limit.
    if (size > kMaximumMessageSize)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::splitMessageParts : maximum message size exceeded");
        return 0;
        // LCOV_EXCL_STOP
    }

    messages.emplace_back(
        std::make_shared<Message>(*smallMsg, protocol::mtVALIDATOR_LIST_COLLECTION),
        sha512Half(*smallMsg),
        smallMsg->blobs_size());
    return messages.back().numVLs;
}

// Build a v2 protocol message using all the VLs with sequence larger than the
// peer's
std::size_t
buildValidatorListMessage(
    std::vector<ValidatorList::MessageWithHash>& messages,
    std::uint64_t peerSequence,
    std::uint32_t rawVersion,
    std::string const& rawManifest,
    std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
    std::size_t maxSize)
{
    XRPL_ASSERT(
        messages.empty(),
        "xrpl::buildValidatorListMessage(std::map<std::size_t, "
        "ValidatorBlobInfo>) : empty messages input");
    protocol::TMValidatorListCollection msg;
    auto const version = rawVersion < 2 ? 2 : rawVersion;
    msg.set_version(version);
    msg.set_manifest(rawManifest);

    for (auto const& [sequence, blobInfo] : blobInfos)
    {
        if (sequence <= peerSequence)
            continue;
        protocol::ValidatorBlobInfo& blob = *msg.add_blobs();
        blob.set_blob(blobInfo.blob);
        blob.set_signature(blobInfo.signature);
        if (blobInfo.manifest)
            blob.set_manifest(*blobInfo.manifest);
    }
    XRPL_ASSERT(
        msg.blobs_size() > 0,
        "xrpl::buildValidatorListMessage(std::map<std::size_t, "
        "ValidatorBlobInfo>) : minimum message blobs");
    if (Message::totalSize(msg) > maxSize)
    {
        // split into smaller messages
        return splitMessage(messages, msg, maxSize);
    }

    messages.emplace_back(
        std::make_shared<Message>(msg, protocol::mtVALIDATOR_LIST_COLLECTION),
        sha512Half(msg),
        msg.blobs_size());
    return messages.back().numVLs;
}

[[nodiscard]]
// static
std::pair<std::size_t, std::size_t>
ValidatorList::buildValidatorListMessages(
    std::uint64_t peerSequence,
    std::size_t maxSequence,
    std::uint32_t rawVersion,
    std::string const& rawManifest,
    std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
    std::vector<ValidatorList::MessageWithHash>& messages,
    std::size_t maxSize /*= kMaximumMessageSize*/)
{
    XRPL_ASSERT(
        !blobInfos.empty(),
        "xrpl::ValidatorList::buildValidatorListMessages : empty messages "
        "input");
    auto numVLs = std::accumulate(
        messages.begin(), messages.end(), 0, [](std::size_t total, MessageWithHash const& m) {
            return total + m.numVLs;
        });
    if (peerSequence < maxSequence)
    {
        if (messages.empty())
        {
            numVLs = buildValidatorListMessage(
                messages, peerSequence, rawVersion, rawManifest, blobInfos, maxSize);
            if (messages.empty())
            {
                // No message was generated. Create an empty placeholder so we
                // don't repeat the work later.
                messages.emplace_back();
            }
        }

        return {maxSequence, numVLs};
    }
    return {0, 0};
}

// static
void
ValidatorList::sendValidatorList(
    Peer& peer,
    std::uint64_t peerSequence,
    PublicKey const& publisherKey,
    std::size_t maxSequence,
    std::uint32_t rawVersion,
    std::string const& rawManifest,
    std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
    std::vector<ValidatorList::MessageWithHash>& messages,
    HashRouter& hashRouter,
    beast::Journal j)
{
    auto const [newPeerSequence, numVLs] = buildValidatorListMessages(
        peerSequence, maxSequence, rawVersion, rawManifest, blobInfos, messages);
    if (newPeerSequence != 0u)
    {
        XRPL_ASSERT(
            !messages.empty(),
            "xrpl::ValidatorList::sendValidatorList : non-empty messages "
            "input");
        // Don't send it next time.
        peer.setPublisherListSequence(publisherKey, newPeerSequence);

        bool sent = false;
        for (auto const& message : messages)
        {
            if (message.message)
            {
                peer.send(message.message);
                hashRouter.addSuppressionPeer(message.hash, peer.id());
                sent = true;
            }
        }
        // The only way sent will be false is if the messages was too big, and
        // thus there will only be one entry without a message
        XRPL_ASSERT(
            sent || messages.size() == 1,
            "xrpl::ValidatorList::sendValidatorList : sent or one message");
        if (sent)
        {
            JLOG(j.debug()) << "Sent " << messages.size()
                            << " validator list collection(s) containing " << numVLs
                            << " validator list(s) for " << strHex(publisherKey)
                            << " with sequence range " << peerSequence << ", " << newPeerSequence
                            << " to " << peer.fingerprint();
        }
    }
}

// static
void
ValidatorList::sendValidatorList(
    Peer& peer,
    std::uint64_t peerSequence,
    PublicKey const& publisherKey,
    std::size_t maxSequence,
    std::uint32_t rawVersion,
    std::string const& rawManifest,
    std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
    HashRouter& hashRouter,
    beast::Journal j)
{
    std::vector<ValidatorList::MessageWithHash> messages;
    sendValidatorList(
        peer,
        peerSequence,
        publisherKey,
        maxSequence,
        rawVersion,
        rawManifest,
        blobInfos,
        messages,
        hashRouter,
        j);
}

// static
void
ValidatorList::buildBlobInfos(
    std::map<std::size_t, ValidatorBlobInfo>& blobInfos,
    ValidatorList::PublisherListCollection const& lists)
{
    auto const& current = lists.current;
    auto const& remaining = lists.remaining;
    blobInfos[current.sequence] = {
        .blob = current.rawBlob,
        .signature = current.rawSignature,
        .manifest = current.rawManifest,
    };
    for (auto const& [sequence, vl] : remaining)
    {
        blobInfos[sequence] = {
            .blob = vl.rawBlob,
            .signature = vl.rawSignature,
            .manifest = vl.rawManifest,
        };
    }
}

// static
std::map<std::size_t, ValidatorBlobInfo>
ValidatorList::buildBlobInfos(ValidatorList::PublisherListCollection const& lists)
{
    std::map<std::size_t, ValidatorBlobInfo> result;
    buildBlobInfos(result, lists);
    return result;
}

// static
void
ValidatorList::broadcastBlobs(
    PublicKey const& publisherKey,
    ValidatorList::PublisherListCollection const& lists,
    std::size_t maxSequence,
    UInt256 const& hash,
    Overlay& overlay,
    HashRouter& hashRouter,
    beast::Journal j)
{
    auto const toSkip = hashRouter.shouldRelay(hash);

    if (toSkip)
    {
        // Build v2 messages on demand and reuse them when possible. Messages
        // are indexed by the peer's `publisherListSequence`; for each sequence,
        // we only send VLs with higher sequences.
        std::map<std::size_t, std::vector<ValidatorList::MessageWithHash>> messages2;
        // If any peers are found that are worth considering, this list will
        // be built to hold info for all of the valid VLs.
        std::map<std::size_t, ValidatorBlobInfo> blobInfos;

        XRPL_ASSERT(
            lists.current.sequence == maxSequence || lists.remaining.count(maxSequence) == 1,
            "xrpl::ValidatorList::broadcastBlobs : valid sequence");
        // Can't use overlay.foreach here because we need to modify
        // the peer, and foreach provides a const&
        for (auto const& peer : overlay.getActivePeers())
        {
            if (!toSkip->contains(peer->id()))
            {
                auto const peerSequence = peer->publisherListSequence(publisherKey).value_or(0);
                if (peerSequence < maxSequence)
                {
                    if (blobInfos.empty())
                        buildBlobInfos(blobInfos, lists);
                    sendValidatorList(
                        *peer,
                        peerSequence,
                        publisherKey,
                        maxSequence,
                        lists.rawVersion,
                        lists.rawManifest,
                        blobInfos,
                        messages2[peerSequence],
                        hashRouter,
                        j);
                    // Don't send it next time.
                    hashRouter.addSuppressionPeer(hash, peer->id());
                }
            }
        }
    }
}

ValidatorList::PublisherListStats
ValidatorList::applyListsAndBroadcast(
    Rules const& rules,
    std::string const& manifest,
    std::uint32_t version,
    std::vector<ValidatorBlobInfo> const& blobs,
    std::string siteUri,
    UInt256 const& hash,
    Overlay& overlay,
    HashRouter& hashRouter,
    NetworkOPs& networkOPs)
{
    auto const result = applyLists(rules, manifest, version, blobs, std::move(siteUri), hash);
    auto const disposition = result.bestDisposition();

    if (disposition == ListDisposition::Accepted)
    {
        bool good = true;

        // localPublisherList never expires, so localPublisherList is excluded
        // from the below check.
        for (auto const& [_, listCollection] : publisherLists_)
        {
            if (listCollection.status != PublisherStatus::Available)
            {
                good = false;
                break;
            }
        }
        if (good)
        {
            networkOPs.clearUNLBlocked();
        }
    }
    bool const broadcast = disposition <= ListDisposition::KnownSequence;

    // this function is only called for PublicKeys which are not specified
    // in the config file (Note: Keys specified in the local config file are
    // stored in ValidatorList::localPublisherList data member).
    if (broadcast && result.status <= PublisherStatus::Expired && result.publisherKey &&
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) publisherKey checked in condition
        // above
        publisherLists_[*result.publisherKey].maxSequence)
    {
        // NOLINTBEGIN(bugprone-unchecked-optional-access) publisherKey and maxSequence checked in
        // condition above
        auto const& pubCollection = publisherLists_[*result.publisherKey];

        broadcastBlobs(
            *result.publisherKey,
            pubCollection,
            *pubCollection.maxSequence,
            hash,
            overlay,
            hashRouter,
            j_);
        // NOLINTEND(bugprone-unchecked-optional-access)
    }

    return result;
}

ValidatorList::PublisherListStats
ValidatorList::applyLists(
    Rules const& rules,
    std::string const& manifest,
    std::uint32_t version,
    std::vector<ValidatorBlobInfo> const& blobs,
    std::string siteUri,
    std::optional<UInt256> const& hash /* = {} */)
{
    if (std::count(std::begin(kSupportedListVersions), std::end(kSupportedListVersions), version) !=
        1)
        return PublisherListStats{ListDisposition::UnsupportedVersion};

    std::scoped_lock const lock{mutex_};

    // Once updateTrusted has seen an amendment enabled, lists are parsed with it enabled.
    passkeyListsEnabled_ = rules.enabled(featurePasskey);
    return applyLists(
        manifest,
        version,
        blobs,
        std::move(siteUri),
        hash,
        rules.enabled(featureQuantum) || quantumListsRebuilt_,
        pq::isEnabled(rules) || uovListsRebuilt_,
        rules.enabled(featureQuantumFalcon) || falconListsRebuilt_,
        rules.enabled(featureQuantumShrincs),
        rules.enabled(featureQuantumSphincs),
        lock);
}

ValidatorList::PublisherListStats
ValidatorList::applyLists(
    std::string const& manifest,
    std::uint32_t version,
    std::vector<ValidatorBlobInfo> const& blobs,
    std::string siteUri,
    std::optional<UInt256> const& hash,
    bool quantum,
    bool uov,
    bool falcon,
    bool shrincs,
    bool sphincs,
    ValidatorList::ScopedLock const& lock)
{
    PublisherListStats result;
    for (auto const& blobInfo : blobs)
    {
        auto stats = applyList(
            manifest,
            blobInfo.manifest,
            blobInfo.blob,
            blobInfo.signature,
            version,
            siteUri,
            hash,
            quantum,
            uov,
            falcon,
            shrincs,
            sphincs,
            lock);

        if (stats.bestDisposition() < result.bestDisposition() ||
            (stats.bestDisposition() == result.bestDisposition() &&
             stats.sequence > result.sequence))
        {
            stats.mergeDispositions(result);
            result = std::move(stats);
        }
        else
        {
            result.mergeDispositions(stats);
        }
        /////////
    }

    // Clean up the collection, because some of the processing may have made it
    // inconsistent
    if (result.publisherKey && publisherLists_.contains(*result.publisherKey))
    {
        // NOLINTBEGIN(bugprone-unchecked-optional-access) publisherKey checked in condition above
        auto& pubCollection = publisherLists_[*result.publisherKey];
        auto& remaining = pubCollection.remaining;
        auto const& current = pubCollection.current;
        for (auto iter = remaining.begin(); iter != remaining.end();)
        {
            auto const next = std::next(iter);
            XRPL_ASSERT(
                next == remaining.end() || next->first > iter->first,
                "xrpl::ValidatorList::applyLists : next is valid");
            if (iter->first <= current.sequence ||
                (next != remaining.end() && next->second.validFrom <= iter->second.validFrom))
            {
                iter = remaining.erase(iter);
            }
            else
            {
                iter = next;
            }
        }

        cacheValidatorFile(lock, *result.publisherKey);

        pubCollection.fullHash = sha512Half(pubCollection);

        result.sequence = *pubCollection.maxSequence;
        // NOLINTEND(bugprone-unchecked-optional-access)
    }

    return result;
}

void
ValidatorList::updatePublisherList(
    PublicKey const& pubKey,
    PublisherList const& current,
    std::vector<PublicKey> const& oldList,
    ValidatorList::ScopedLock const&)
{
    // Update keyListings_ for added and removed keys
    std::vector<PublicKey> const& publisherList = current.list;
    std::vector<std::string> const& manifests = current.manifests;
    auto iNew = publisherList.begin();
    auto iOld = oldList.begin();
    while (iNew != publisherList.end() || iOld != oldList.end())
    {
        if (iOld == oldList.end() || (iNew != publisherList.end() && *iNew < *iOld))
        {
            // Increment list count for added keys
            ++keyListings_[*iNew];
            // Key is now listed: free its untrusted slot if it had one.
            validatorManifests_.promoteToTrusted(*iNew);
            ++iNew;
        }
        else if (iNew == publisherList.end() || (iOld != oldList.end() && *iOld < *iNew))
        {
            // Decrement list count for removed keys
            if (keyListings_[*iOld] <= 1)
            {
                keyListings_.erase(*iOld);
            }
            else
            {
                --keyListings_[*iOld];
            }
            ++iOld;
        }
        else
        {
            ++iNew;
            ++iOld;
        }
    }

    if (publisherList.empty())
    {
        JLOG(j_.warn()) << "No validator keys included in valid list";
    }

    for (auto const& valManifest : manifests)
    {
        // parseListEntries held each manifest to the bound of the rules it parsed the list with.
        auto m = deserializeManifest(
            base64Decode(valManifest), j_, maxListedValidatorManifestBytes(true, true, true, true));

        if (!m || !keyListings_.contains(m->masterKey))
        {
            JLOG(j_.warn()) << "List for " << strHex(pubKey)
                            << " contained untrusted validator manifest";
            continue;
        }

        if (auto const r = validatorManifests_.applyManifest(
                std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
            r == ManifestDisposition::Invalid)
        {
            JLOG(j_.warn()) << "List for " << strHex(pubKey)
                            << " contained invalid validator manifest";
        }
    }
}

ValidatorList::PublisherListStats
ValidatorList::applyList(
    std::string const& globalManifest,
    std::optional<std::string> const& localManifest,
    std::string const& blob,
    std::string const& signature,
    std::uint32_t version,
    std::string siteUri,
    std::optional<UInt256> const& hash,
    bool quantum,
    bool uov,
    bool falcon,
    bool shrincs,
    bool sphincs,
    ValidatorList::ScopedLock const& lock)
{
    using namespace std::string_literals;

    json::Value list;
    auto const& manifest = localManifest ? *localManifest : globalManifest;
    // Reject an oversized manifest before decoding it, so we do not allocate
    // memory for an input that cannot be a valid manifest. deserializeManifest
    // also enforces the decoded-byte limit, but checking here avoids the
    // base64 decode entirely.
    //
    // Without QuantumUOV a manifest is held to the bound of one with no uov key: one with
    // Dilithium keys with Quantum, one with secp256k1 or Ed25519 keys without. A longer one
    // is parsed only when its master key form names a publisher configured by its 0xF2
    // reference: that publisher's list is kept unapplied until QuantumUOV is enabled. The key
    // form is read at its fixed place, before the rest is parsed.
    if (manifest.size() > kMaxManifestBase64)
    {
        JLOG(j_.warn()) << "UNL manifest exceeds maximum size";
        return PublisherListStats{ListDisposition::Invalid};
    }
    // A manifest with Falcon keys and no Dilithium key is held to its own bound with QuantumFalcon.
    // A manifest with SHRINCS keys is held to its own bound with QuantumShrincs.
    // A manifest with SLH-DSA keys is held to its own bound with QuantumSphincs.
    std::size_t const preUovBytes =
        maxListedValidatorManifestBytes(quantum, falcon, shrincs, sphincs);
    bool const preUovBound = !uov && manifest.size() <= base64::encodedSize(preUovBytes);
    auto const decoded = base64Decode(manifest);
    if (!uov && !preUovBound)
    {
        auto const reference = manifestMasterReference(makeSlice(decoded));
        if (!reference || !publisherLists_.contains(*reference))
        {
            JLOG(j_.warn()) << "UNL manifest exceeds maximum size";
            return PublisherListStats{ListDisposition::Invalid};
        }
    }
    auto m = deserializeManifest(decoded, j_, preUovBound ? preUovBytes : kMaxManifestBytes);
    if (!m)
    {
        JLOG(j_.warn()) << "UNL manifest cannot be deserialized";
        return PublisherListStats{ListDisposition::Invalid};
    }
    if (!uov && !preUovBound)
    {
        return keepUovList(
            *m,
            KeptList{
                .globalManifest = globalManifest,
                .localManifest = localManifest,
                .blob = blob,
                .signature = signature,
                .version = version,
                .siteUri = std::move(siteUri),
                .hash = hash,
            },
            lock);
    }
    if (!manifestKeysEnabled(*m, quantum, uov, falcon, shrincs, sphincs))
    {
        JLOG(j_.warn()) << "UNL manifest has a key the rules do not accept";
        return PublisherListStats{ListDisposition::Invalid};
    }

    auto [result, pubKeyOpt] = verify(lock, list, std::move(*m), blob, signature);

    if (!pubKeyOpt)
    {
        JLOG(j_.warn()) << "UNL manifest is signed with an unrecognized master public key";
        return PublisherListStats{result};
    }

    if (!publicKeyType(*pubKeyOpt))
    {
        // This is an impossible situation because we will never load an
        // invalid public key type (see checks in `ValidatorList::load`) however
        // we can only arrive here if the key used by the manifest matched one
        // of the loaded keys
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::ValidatorList::applyList : invalid public key type");
        return PublisherListStats{result};
        // LCOV_EXCL_STOP
    }

    PublicKey const pubKey = *pubKeyOpt;
    if (result > ListDisposition::Pending)
    {
        if (publisherLists_.contains(pubKey))
        {
            auto const& pubCollection = publisherLists_[pubKey];
            if (pubCollection.maxSequence &&
                (result == ListDisposition::SameSequence ||
                 result == ListDisposition::KnownSequence))
            {
                // We've seen something valid list for this publisher
                // already, so return what we know about it.
                return PublisherListStats{
                    result, pubKey, pubCollection.status, *pubCollection.maxSequence};
            }
        }
        return PublisherListStats{result};
    }

    // Update publisher's list
    auto& pubCollection = publisherLists_[pubKey];
    auto const sequence = list[jss::sequence].asUInt();
    auto const accepted =
        (result == ListDisposition::Accepted || result == ListDisposition::Expired);

    if (accepted)
    {
        pubCollection.status = result == ListDisposition::Accepted ? PublisherStatus::Available
                                                                   : PublisherStatus::Expired;
    }
    pubCollection.rawManifest = globalManifest;
    if (!pubCollection.maxSequence || sequence > *pubCollection.maxSequence)
        pubCollection.maxSequence = sequence;

    json::Value const& newList = list[jss::validators];
    std::vector<PublicKey> oldList;
    if (accepted && pubCollection.remaining.contains(sequence))
    {
        // We've seen this list before and stored it in "remaining". The
        // normal expected process is that the processed list would have
        // already been moved in to "current" by "updateTrusted()", but race
        // conditions are possible, or the node may have lost sync, so do
        // some of that work here.
        auto& publisher = pubCollection.current;
        // Copy the old validator list
        oldList = std::move(pubCollection.current.list);
        // Move the publisher info from "remaining" to "current"
        publisher = std::move(pubCollection.remaining[sequence]);
        // Remove the entry in "remaining"
        pubCollection.remaining.erase(sequence);
        // Done
        XRPL_ASSERT(
            publisher.sequence == sequence,
            "xrpl::ValidatorList::applyList : publisher sequence match");
    }
    else
    {
        auto& publisher = accepted ? pubCollection.current : pubCollection.remaining[sequence];
        publisher.sequence = sequence;
        publisher.validFrom = TimeKeeper::time_point{TimeKeeper::duration{
            list.isMember(jss::effective) ? list[jss::effective].asUInt() : 0}};
        publisher.validUntil =
            TimeKeeper::time_point{TimeKeeper::duration{list[jss::expiration].asUInt()}};
        publisher.siteUri = std::move(siteUri);
        publisher.rawBlob = blob;
        publisher.rawSignature = signature;
        publisher.rawManifest = localManifest;
        if (hash)
            publisher.hash = *hash;

        // Copy the old validator list
        oldList = std::move(publisher.list);
        // Build the new validator list from "newList"
        parseListEntries(
            newList,
            quantum,
            uov,
            falcon,
            shrincs,
            sphincs,
            passkeyListsEnabled_,
            publisher.list,
            publisher.manifests,
            j_);
    }
    // If this publisher has ever sent a more updated version than the one
    // in this file, keep it. This scenario is unlikely, but legal.
    pubCollection.rawVersion = std::max(pubCollection.rawVersion, version);
    if (!pubCollection.remaining.empty())
    {
        // If there are any pending VLs, then this collection must be at least
        // version 2.
        pubCollection.rawVersion = std::max(pubCollection.rawVersion, 2u);
    }

    PublisherListStats const applyResult{
        result, pubKey, pubCollection.status, *pubCollection.maxSequence};

    if (accepted)
    {
        updatePublisherList(pubKey, pubCollection.current, oldList, lock);
    }

    return applyResult;
}

void
ValidatorList::rebuildListsForQuantum(
    ValidatorList::ScopedLock const& lock,
    NetClock::time_point closeTime,
    bool shrincs,
    bool sphincs)
{
    // Re-parse a stored blob with featureQuantum enabled. verify() accepted the blob when it was
    // applied, so it parses; a blob that does not is left as it is.
    auto const reparse = [this, shrincs, sphincs](PublisherList& publisher) {
        json::Value list;
        json::Reader r;
        if (!r.parse(base64Decode(publisher.rawBlob), list) || !list.isMember(jss::validators) ||
            !list[jss::validators].isArray())
            return false;
        std::vector<PublicKey> keys;
        std::vector<std::string> manifests;
        parseListEntries(
            list[jss::validators],
            true,
            uovListsRebuilt_,
            falconListsRebuilt_,
            shrincs,
            sphincs,
            passkeyListsEnabled_,
            keys,
            manifests,
            j_);
        publisher.list = std::move(keys);
        publisher.manifests = std::move(manifests);
        return true;
    };

    for (auto& [pubKey, collection] : publisherLists_)
    {
        // A pending list is applied by updatePublisherList when it becomes current, which can be
        // after the current list expired.
        for (auto& [sequence, pending] : collection.remaining)
            reparse(pending);

        // removePublisherList clears an expired or revoked current list but keeps its blob, which
        // must not bring the list back.
        if (collection.status != PublisherStatus::Available ||
            collection.current.validUntil <= closeTime)
            continue;

        // Re-parsing with Quantum enabled only adds keys, so oldList is a subset of the new list.
        auto const oldList = collection.current.list;
        if (reparse(collection.current))
            updatePublisherList(pubKey, collection.current, oldList, lock);
    }

    quantumListsRebuilt_ = true;
}

void
ValidatorList::rebuildListsForFalcon(
    ValidatorList::ScopedLock const& lock,
    NetClock::time_point closeTime,
    bool shrincs,
    bool sphincs)
{
    // Re-parse a stored blob with featureQuantumFalcon enabled. verify() accepted the blob when it
    // was applied, so it parses; a blob that does not is left as it is.
    auto const reparse = [this, shrincs, sphincs](PublisherList& publisher) {
        json::Value list;
        json::Reader r;
        if (!r.parse(base64Decode(publisher.rawBlob), list) || !list.isMember(jss::validators) ||
            !list[jss::validators].isArray())
            return false;
        std::vector<PublicKey> keys;
        std::vector<std::string> manifests;
        parseListEntries(
            list[jss::validators],
            quantumListsRebuilt_,
            uovListsRebuilt_,
            true,
            shrincs,
            sphincs,
            passkeyListsEnabled_,
            keys,
            manifests,
            j_);
        publisher.list = std::move(keys);
        publisher.manifests = std::move(manifests);
        return true;
    };

    for (auto& [pubKey, collection] : publisherLists_)
    {
        // A pending list is applied by updatePublisherList when it becomes current, which can be
        // after the current list expired.
        for (auto& [sequence, pending] : collection.remaining)
            reparse(pending);

        // removePublisherList clears an expired or revoked current list but keeps its blob, which
        // must not bring the list back.
        if (collection.status != PublisherStatus::Available ||
            collection.current.validUntil <= closeTime)
            continue;

        // Re-parsing with QuantumFalcon enabled only adds keys, so oldList is a subset of the new
        // list.
        auto const oldList = collection.current.list;
        if (reparse(collection.current))
            updatePublisherList(pubKey, collection.current, oldList, lock);
    }

    falconListsRebuilt_ = true;
}

ValidatorList::PublisherListStats
ValidatorList::keepUovList(Manifest const& m, KeptList kept, ValidatorList::ScopedLock const&)
{
    // The manifest's master key is the reference of its key form, so this finds only the
    // publisher configured by that reference.
    if (!publisherLists_.contains(m.masterKey))
    {
        JLOG(j_.warn()) << "UNL manifest is signed by an unrecognized publisher key: "
                        << strHex(m.masterKey);
        return PublisherListStats{ListDisposition::Untrusted};
    }

    // Only lists the publisher's keys signed are kept, so a peer cannot replace a kept list.
    auto const signedByPublisher = [&m, &kept] {
        if (!m.verify())
            return false;
        if (m.revoked())
            return true;
        auto const sig = strUnHex(kept.signature);
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) not revoked, so it has one
        auto const& signingKey = *m.signingKey;
        return sig &&
            listSignatureValid(
                   signingKey,
                   m.signingKeyForm,
                   makeSlice(base64Decode(kept.blob)),
                   makeSlice(*sig));
    };
    if (!signedByPublisher())
    {
        JLOG(j_.warn()) << "Invalid list from uov publisher: " << strHex(m.masterKey);
        return PublisherListStats{ListDisposition::Invalid};
    }

    // The sequence in a kept list's blob, or 0 for a blob without one, which verify() would refuse.
    auto const sequenceOf = [](KeptList const& l) -> std::uint32_t {
        json::Value list;
        json::Reader r;
        if (!r.parse(base64Decode(l.blob), list) || !list.isMember(jss::sequence) ||
            !list[jss::sequence].isInt())
            return 0;
        return list[jss::sequence].asUInt();
    };

    // The manifest applyList reads for a kept list: its own, else the global one.
    auto const manifestOf = [](KeptList const& l) -> std::string const& {
        return l.localManifest ? *l.localManifest : l.globalManifest;
    };

    // The lists are kept by sequence, lowest first, so a replay of older lists cannot push out
    // the newest one. A copy of a kept list differs from it only in a manifest applyList does
    // not read, so it is not kept again.
    auto& lists = keptUovLists_[m.masterKey];
    if (std::ranges::none_of(lists, [&kept, &manifestOf](KeptList const& l) {
            return l.blob == kept.blob && l.signature == kept.signature &&
                manifestOf(l) == manifestOf(kept);
        }))
    {
        auto const at = std::ranges::upper_bound(lists, sequenceOf(kept), {}, sequenceOf);
        lists.insert(at, std::move(kept));
        if (lists.size() > kMaxSupportedBlobs)
            lists.erase(lists.begin());
    }

    JLOG(j_.info()) << "Kept a list from uov publisher " << strHex(m.masterKey)
                    << " until QuantumUOV is enabled";
    return PublisherListStats{ListDisposition::Kept};
}

void
ValidatorList::rebuildListsForUov(ValidatorList::ScopedLock const& lock, bool shrincs, bool sphincs)
{
    uovListsRebuilt_ = true;
    auto kept = std::exchange(keptUovLists_, {});
    for (auto& [publisherKey, lists] : kept)
    {
        for (auto& l : lists)
        {
            applyLists(
                l.globalManifest,
                l.version,
                {{.blob = l.blob, .signature = l.signature, .manifest = l.localManifest}},
                std::move(l.siteUri),
                l.hash,
                quantumListsRebuilt_,
                true,
                falconListsRebuilt_,
                shrincs,
                sphincs,
                lock);
        }
    }
}

std::vector<std::string>
ValidatorList::loadLists()
{
    using namespace std::string_literals;
    using namespace std::filesystem;

    std::scoped_lock const lock{mutex_};

    std::vector<std::string> sites;
    sites.reserve(publisherLists_.size());
    for (auto const& [pubKey, publisherCollection] : publisherLists_)
    {
        std::error_code ec;

        if (publisherCollection.status == PublisherStatus::Available)
            continue;

        std::filesystem::path const filename = getCacheFileName(lock, pubKey);

        auto const fullPath{canonical(filename, ec)};
        if (ec)
            continue;

        auto size = file_size(fullPath, ec);
        if (!ec && (size == 0u))
        {
            // Treat an empty file as a missing file, because
            // nobody else is going to write it.
            ec = make_error_code(std::errc::no_such_file_or_directory);
        }
        if (ec)
            continue;

        std::string const prefix = [&fullPath] {
#if _MSC_VER  // MSVC: Windows paths need a leading / added
            {
                return fullPath.root_path() == "/"s ? "file://" : "file:///";
            }
#else
            {
                (void)fullPath;
                return "file://";
            }
#endif
        }();
        sites.emplace_back(prefix + fullPath.string());
    }

    // Then let the ValidatorSites do the rest of the work.
    return sites;
}

// The returned PublicKey value is read from the manifest. Manifests do not
// contain the default-constructed public keys
std::pair<ListDisposition, std::optional<PublicKey>>
ValidatorList::verify(
    ValidatorList::ScopedLock const& lock,
    json::Value& list,
    Manifest manifest,
    std::string const& blob,
    std::string const& signature)
{
    // A uov master key is 0xF2 and SHA-512-half of the key form the manifest carries, so a
    // publisher configured by that reference matches only a manifest with that key form.
    if (!publisherLists_.contains(manifest.masterKey))
    {
        JLOG(j_.warn()) << "UNL manifest is signed by an unrecognized publisher key: "
                        << strHex(manifest.masterKey);
        return {ListDisposition::Untrusted, {}};
    }

    PublicKey masterPubKey = manifest.masterKey;
    auto const revoked = manifest.revoked();

    // Publisher keys are configured/trusted (checked above), so bypass the
    // untrusted cap.
    auto const result = publisherManifests_.applyManifest(
        std::move(manifest), ManifestRateLimitCapPolicy::Uncapped);

    if (revoked && result == ManifestDisposition::Accepted)
    {
        removePublisherList(lock, masterPubKey, PublisherStatus::Revoked);
        // If the manifest is revoked, no future list is valid either
        publisherLists_[masterPubKey].remaining.clear();
    }

    auto const signingKey = publisherManifests_.getSigningKey(masterPubKey);

    if (revoked || !signingKey || result == ManifestDisposition::Invalid)
        return {ListDisposition::Untrusted, masterPubKey};

    auto const sig = strUnHex(signature);
    auto const data = base64Decode(blob);
    if (!sig)
    {
        JLOG(j_.warn()) << "Invalid signature format in manifest from publisher: "
                        << strHex(masterPubKey);
        return {ListDisposition::Invalid, masterPubKey};
    }

    if (!listSignatureValid(
            *signingKey,
            publisherManifests_.getSigningKeyForm(*signingKey),
            makeSlice(data),
            makeSlice(*sig)))
    {
        JLOG(j_.warn()) << "Invalid signature in manifest from publisher: " << strHex(masterPubKey);
        return {ListDisposition::Invalid, masterPubKey};
    }

    json::Reader r;
    if (!r.parse(data, list))
    {
        JLOG(j_.warn()) << "Invalid JSON in validator list from publisher: "
                        << strHex(masterPubKey);
        return {ListDisposition::Invalid, masterPubKey};
    }

    if (list.isMember(jss::sequence) && list[jss::sequence].isInt() &&
        list.isMember(jss::expiration) && list[jss::expiration].isInt() &&
        (!list.isMember(jss::effective) || list[jss::effective].isInt()) &&
        list.isMember(jss::validators) && list[jss::validators].isArray())
    {
        auto const sequence = list[jss::sequence].asUInt();
        auto const validFrom = TimeKeeper::time_point{TimeKeeper::duration{
            list.isMember(jss::effective) ? list[jss::effective].asUInt() : 0}};
        auto const validUntil =
            TimeKeeper::time_point{TimeKeeper::duration{list[jss::expiration].asUInt()}};
        auto const now = timeKeeper_.now();
        auto const& listCollection = publisherLists_[masterPubKey];
        if (validUntil <= validFrom)
        {
            return {ListDisposition::Invalid, masterPubKey};
        }
        if (sequence < listCollection.current.sequence)
        {
            return {ListDisposition::Stale, masterPubKey};
        }
        if (sequence == listCollection.current.sequence)
        {
            return {ListDisposition::SameSequence, masterPubKey};
        }
        if (validUntil <= now)
        {
            return {ListDisposition::Expired, masterPubKey};
        }
        if (validFrom > now)
        {
            // Not yet valid. Return pending if one of the following is true
            // * There's no maxSequence, indicating this is the first blob seen
            //   for this publisher
            // * The sequence is larger than the maxSequence, indicating this
            //   blob is new
            // * There's no entry for this sequence AND this blob is valid
            //   before the last blob, indicating blobs may be processing out of
            //    order. This may result in some duplicated processing, but
            //   prevents the risk of missing valid data. Else return
            //   known_sequence
            return !listCollection.maxSequence || sequence > *listCollection.maxSequence ||
                    (!listCollection.remaining.contains(sequence) &&
                     validFrom < listCollection.remaining.at(*listCollection.maxSequence).validFrom)
                ? std::make_pair(ListDisposition::Pending, masterPubKey)
                : std::make_pair(ListDisposition::KnownSequence, masterPubKey);
        }
    }
    else
    {
        JLOG(j_.warn()) << "Invalid JSON in validator list from publisher: "
                        << strHex(masterPubKey);
        return {ListDisposition::Invalid, masterPubKey};
    }

    return {ListDisposition::Accepted, masterPubKey};
}

bool
ValidatorList::listed(PublicKey const& identity) const
{
    std::shared_lock const readLock{mutex_};

    auto const pubKey = validatorManifests_.getMasterKey(identity);
    return keyListings_.contains(pubKey);
}

bool
ValidatorList::trusted(ValidatorList::SharedLock const&, PublicKey const& identity) const
{
    auto const pubKey = validatorManifests_.getMasterKey(identity);
    return trustedMasterKeys_.contains(pubKey);
}

bool
ValidatorList::trusted(PublicKey const& identity) const
{
    std::shared_lock const readLock{mutex_};
    return trusted(readLock, identity);
}

std::optional<PublicKey>
ValidatorList::getListedKey(PublicKey const& identity) const
{
    std::shared_lock const readLock{mutex_};

    auto pubKey = validatorManifests_.getMasterKey(identity);
    if (keyListings_.contains(pubKey))
        return pubKey;
    return std::nullopt;
}

std::optional<PublicKey>
ValidatorList::getTrustedKey(ValidatorList::SharedLock const&, PublicKey const& identity) const
{
    auto pubKey = validatorManifests_.getMasterKey(identity);
    if (trustedMasterKeys_.contains(pubKey))
        return pubKey;
    return std::nullopt;
}

std::optional<PublicKey>
ValidatorList::getTrustedKey(PublicKey const& identity) const
{
    std::shared_lock const readLock{mutex_};

    return getTrustedKey(readLock, identity);
}

bool
ValidatorList::trustedPublisher(PublicKey const& identity) const
{
    std::shared_lock const readLock{mutex_};
    return (identity.size() != 0u) && publisherLists_.contains(identity) &&
        publisherLists_.at(identity).status < PublisherStatus::Revoked;
}

std::optional<PublicKey>
ValidatorList::localPublicKey() const
{
    std::shared_lock const readLock{mutex_};
    return localPubKey_;
}

bool
ValidatorList::removePublisherList(
    ValidatorList::ScopedLock const&,
    PublicKey const& publisherKey,
    PublisherStatus reason)
{
    XRPL_ASSERT(
        reason != PublisherStatus::Available && reason != PublisherStatus::Unavailable,
        "xrpl::ValidatorList::removePublisherList : valid reason input");
    auto const iList = publisherLists_.find(publisherKey);
    if (iList == publisherLists_.end())
        return false;

    JLOG(j_.debug()) << "Removing validator list for publisher " << strHex(publisherKey);

    for (auto const& val : iList->second.current.list)
    {
        auto const& iVal = keyListings_.find(val);
        if (iVal == keyListings_.end())
            continue;

        if (iVal->second <= 1)
        {
            keyListings_.erase(iVal);
        }
        else
        {
            --iVal->second;
        }
    }

    iList->second.current.list.clear();
    iList->second.status = reason;

    return true;
}

std::size_t
ValidatorList::count(ValidatorList::SharedLock const&) const
{
    return publisherLists_.size() + static_cast<size_t>(!localPublisherList_.list.empty());
}

std::size_t
ValidatorList::count() const
{
    std::shared_lock const readLock{mutex_};
    return count(readLock);
}

std::optional<TimeKeeper::time_point>
ValidatorList::expires(ValidatorList::SharedLock const&) const
{
    std::optional<TimeKeeper::time_point> res{};
    for (auto const& [_, collection] : publisherLists_)
    {
        // Unfetched
        auto const& current = collection.current;
        if (current.validUntil == TimeKeeper::time_point{})
        {
            return std::nullopt;
        }

        // Find the latest validUntil in a chain where the next validFrom
        // overlaps with the previous validUntil. applyLists has already cleaned
        // up the list so the validFrom dates are guaranteed increasing.
        auto chainedExpiration = current.validUntil;
        for (auto const& [sequence, check] : collection.remaining)
        {
            (void)sequence;
            if (check.validFrom <= chainedExpiration)
            {
                chainedExpiration = check.validUntil;
            }
            else
            {
                break;
            }
        }

        // Earliest
        if (!res || chainedExpiration < *res)
        {
            res = chainedExpiration;
        }
    }

    if (!localPublisherList_.list.empty())
    {
        PublisherList const collection = localPublisherList_;
        // Unfetched
        auto const& current = collection;
        auto const chainedExpiration = current.validUntil;

        // Earliest
        if (!res || chainedExpiration < *res)
        {
            res = chainedExpiration;
        }
    }
    return res;
}

std::optional<TimeKeeper::time_point>
ValidatorList::expires() const
{
    std::shared_lock const readLock{mutex_};
    return expires(readLock);
}

json::Value
ValidatorList::getJson() const
{
    json::Value res(json::ValueType::Object);

    std::shared_lock const readLock{mutex_};

    res[jss::validation_quorum] = static_cast<json::UInt>(quorum_);

    {
        auto& x = (res[jss::validator_list] = json::ValueType::Object);

        x[jss::count] = static_cast<json::UInt>(count(readLock));

        if (auto when = expires(readLock))
        {
            if (*when == TimeKeeper::time_point::max())
            {
                x[jss::expiration] = "never";
                x[jss::status] = "active";
            }
            else
            {
                x[jss::expiration] = to_string(*when);

                if (*when > timeKeeper_.now())
                {
                    x[jss::status] = "active";
                }
                else
                {
                    x[jss::status] = "expired";
                }
            }
        }
        else
        {
            x[jss::status] = "unknown";
            x[jss::expiration] = "unknown";
        }

        x[jss::validator_list_threshold] = json::UInt(listThreshold_);
    }

    // Validator keys listed in the local config file
    json::Value& jLocalStaticKeys = (res[jss::local_static_keys] = json::ValueType::Array);

    for (auto const& key : localPublisherList_.list)
        jLocalStaticKeys.append(toNodePublicText(key));

    // Publisher lists
    json::Value& jPublisherLists = (res[jss::publisher_lists] = json::ValueType::Array);
    for (auto const& [publicKey, pubCollection] : publisherLists_)
    {
        json::Value& curr = jPublisherLists.append(json::ValueType::Object);
        curr[jss::pubkey_publisher] = strHex(publicKey);
        curr[jss::available] = pubCollection.status == PublisherStatus::Available;

        auto const appendList = [](PublisherList const& publisherList, json::Value& target) {
            target[jss::uri] = publisherList.siteUri;
            if (publisherList.validUntil != TimeKeeper::time_point{})
            {
                target[jss::seq] = static_cast<json::UInt>(publisherList.sequence);
                target[jss::expiration] = to_string(publisherList.validUntil);
            }
            if (publisherList.validFrom != TimeKeeper::time_point{})
                target[jss::effective] = to_string(publisherList.validFrom);
            json::Value& keys = (target[jss::list] = json::ValueType::Array);
            for (auto const& key : publisherList.list)
            {
                keys.append(toNodePublicText(key));
            }
        };
        {
            auto const& current = pubCollection.current;
            appendList(current, curr);
            if (current.validUntil != TimeKeeper::time_point{})
            {
                curr[jss::version] = pubCollection.rawVersion;
            }
        }

        json::Value remaining(json::ValueType::Array);
        for (auto const& [sequence, future] : pubCollection.remaining)
        {
            using namespace std::chrono_literals;

            (void)sequence;
            json::Value& r = remaining.append(json::ValueType::Object);
            appendList(future, r);
            // Race conditions can happen, so make this check "fuzzy"
            XRPL_ASSERT(
                future.validFrom > timeKeeper_.now() + 600s,
                "xrpl::ValidatorList::getJson : minimum valid from");
        }
        if (remaining.size() != 0u)
            curr[jss::remaining] = std::move(remaining);
    }

    // Trusted validator keys
    json::Value& jValidatorKeys = (res[jss::trusted_validator_keys] = json::ValueType::Array);
    for (auto const& k : trustedMasterKeys_)
    {
        jValidatorKeys.append(toNodePublicText(k));
    }

    // signing keys
    json::Value& jSigningKeys = (res[jss::signing_keys] = json::ValueType::Object);
    validatorManifests_.forEachManifest([&jSigningKeys, this](Manifest const& manifest) {
        auto const it = keyListings_.find(manifest.masterKey);
        if (it != keyListings_.end() && manifest.signingKey)
        {
            jSigningKeys[toNodePublicText(manifest.masterKey)] =
                toNodePublicText(*manifest.signingKey);
        }
    });

    // Negative UNL
    if (!negativeUNL_.empty())
    {
        json::Value& jNegativeUNL = (res[jss::NegativeUNL] = json::ValueType::Array);
        for (auto const& k : negativeUNL_)
        {
            jNegativeUNL.append(toNodePublicText(k));
        }
    }

    return res;
}

void
ValidatorList::forEachListed(std::function<void(PublicKey const&, bool)> func) const
{
    std::shared_lock const readLock{mutex_};

    for (auto const& v : keyListings_)
        func(v.first, trusted(readLock, v.first));
}

void
ValidatorList::forEachAvailable(
    std::function<void(
        std::string const& manifest,
        std::uint32_t version,
        std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
        PublicKey const& pubKey,
        std::size_t maxSequence,
        UInt256 const& hash)> func) const
{
    std::shared_lock const readLock{mutex_};

    for (auto const& [key, plCollection] : publisherLists_)
    {
        if (plCollection.status != PublisherStatus::Available)
            continue;
        XRPL_ASSERT(
            plCollection.maxSequence.value_or(0) != 0,
            "xrpl::ValidatorList::for_each_available : nonzero maxSequence");
        func(
            plCollection.rawManifest,
            plCollection.rawVersion,
            buildBlobInfos(plCollection),
            key,
            plCollection.maxSequence.value_or(0),
            plCollection.fullHash);
    }
}

std::optional<json::Value>
ValidatorList::getAvailable(
    std::string_view pubKey,
    std::optional<std::uint32_t> forceVersion /* = {} */)
{
    std::shared_lock const readLock{mutex_};

    auto const keyBlob = strUnHex(pubKey);

    // The key of a configured publisher: classical, Dilithium or a 0xF2 reference.
    // A Falcon key too, and a SHRINCS key and a SLH-DSA key.
    if (!keyBlob || !validatorMasterKeyEnabled(makeSlice(*keyBlob), true, true, true, true, true))
    {
        JLOG(j_.warn()) << "Invalid requested validator list publisher key: " << pubKey;
        return {};
    }

    auto const id = PublicKey(makeSlice(*keyBlob));

    auto const iter = publisherLists_.find(id);

    if (iter == publisherLists_.end() || iter->second.status != PublisherStatus::Available)
        return {};

    json::Value value = buildFileData(std::string{pubKey}, iter->second, forceVersion, j_);

    return value;
}

std::size_t
ValidatorList::calculateQuorum(
    std::size_t unlSize,
    std::size_t effectiveUnlSize,
    std::size_t seenSize)
{
    // Use quorum if specified via command line.
    if (minimumQuorum_ > 0)
    {
        // NOLINTBEGIN(bugprone-unchecked-optional-access) minimumQuorum_ > 0 implies it has a value
        JLOG(j_.warn()) << "Using potentially unsafe quorum of " << *minimumQuorum_
                        << " as specified on the command line";
        return *minimumQuorum_;
        // NOLINTEND(bugprone-unchecked-optional-access)
    }

    if (!publisherLists_.empty())
    {
        // Do not use achievable quorum until lists from a sufficient number of
        // configured publishers are available
        std::size_t unavailable = 0;
        for (auto const& list : publisherLists_)
        {
            if (list.second.status != PublisherStatus::Available)
                unavailable += 1;
        }
        // There are two, subtly different, sides to list threshold:
        //
        // 1. The minimum required intersection between lists listThreshold_
        //    for a validator to be included in trustedMasterKeys_.
        //    If this many (or more) publishers are unavailable, we are likely
        //    to NOT include a validator which otherwise would have been used.
        //    We disable quorum if this happens.
        // 2. The minimum number of publishers which, when unavailable, will
        //    prevent us from hitting the above threshold on ANY validator.
        //    This is calculated as:
        //      N - M + 1
        //    where
        //      N: number of publishers i.e. publisherLists_.size()
        //      M: minimum required intersection i.e. listThreshold_
        //    If this happens, we still have this local validator and we do not
        //    want it to form a quorum of 1, so we disable quorum as well.
        //
        // We disable quorum if the number of unavailable publishers exceeds
        // either of the above thresholds
        auto const errorThreshold = std::min(
            listThreshold_,  //
            publisherLists_.size() - listThreshold_ + 1);
        XRPL_ASSERT(
            errorThreshold > 0, "xrpl::ValidatorList::calculateQuorum : nonzero error threshold");
        if (unavailable >= errorThreshold)
            return std::numeric_limits<std::size_t>::max();
    }

    // Use an 80% quorum to balance fork safety, liveness, and required UNL
    // overlap.
    //
    // Theorem 8 of the Analysis of the XRP Ledger Consensus Protocol
    // (https://arxiv.org/abs/1802.07242) says:
    //     XRP LCP guarantees fork safety if Oi,j > nj/2 + ni − qi + ti,j
    //     for every pair of nodes Pi, Pj.
    //
    // ni: size of Pi's UNL
    // nj: size of Pj's UNL
    // Oi,j: number of validators in both UNLs
    // qi: validation quorum for Pi's UNL
    // ti, tj: maximum number of allowed Byzantine faults in Pi and Pj's
    // UNLs ti,j: min{ti, tj, Oi,j}
    //
    // Assume ni < nj, meaning and ti,j = ti
    //
    // For qi = .8*ni, we make ti <= .2*ni
    // (We could make ti lower and tolerate less UNL overlap. However in
    // order to prioritize safety over liveness, we need ti >= ni - qi)
    //
    // An 80% quorum allows two UNLs to safely have < .2*ni unique
    // validators between them:
    //
    // pi = ni - Oi,j
    // pj = nj - Oi,j
    //
    // Oi,j > nj/2 + ni − qi + ti,j
    // ni - pi > (ni - pi + pj)/2 + ni − .8*ni + .2*ni
    // pi + pj < .2*ni
    //
    // Note that the negative UNL protocol introduced the
    // AbsoluteMinimumQuorum which is 60% of the original UNL size. The
    // effective quorum should not be lower than it.
    return static_cast<std::size_t>(
        std::max(std::ceil(effectiveUnlSize * 0.8f), std::ceil(unlSize * 0.6f)));
}

TrustChanges
ValidatorList::updateTrusted(
    HashSet<NodeID> const& seenValidators,
    NetClock::time_point closeTime,
    NetworkOPs& ops,
    Overlay& overlay,
    HashRouter& hashRouter,
    bool quantumEnabled,
    bool uovEnabled,
    bool falconEnabled,
    bool shrincsEnabled,
    bool sphincsEnabled)
{
    using namespace std::chrono_literals;
    if (timeKeeper_.now() > closeTime + 30s)
        closeTime = timeKeeper_.now();

    std::scoped_lock const lock{mutex_};

    // The first round with featureQuantum enabled re-parses the stored lists, whose Dilithium
    // entries were dropped before it was.
    bool const rebuiltForQuantum = quantumEnabled && !quantumListsRebuilt_;
    if (rebuiltForQuantum)
        rebuildListsForQuantum(lock, closeTime, shrincsEnabled, sphincsEnabled);

    // The first round with featureQuantumFalcon enabled re-parses the stored lists, whose Falcon
    // entries were dropped before it was. It runs after the Quantum rebuild, so a list is
    // re-parsed with Quantum when it is enabled.
    bool const rebuiltForFalcon = falconEnabled && !falconListsRebuilt_;
    if (rebuiltForFalcon)
        rebuildListsForFalcon(lock, closeTime, shrincsEnabled, sphincsEnabled);

    // The first round with QuantumUOV enabled applies the lists kept from publishers with a uov
    // key. It runs after the Quantum rebuild, so a kept list is parsed with Quantum when it is
    // enabled.
    bool const rebuiltForUov = uovEnabled && !uovListsRebuilt_;
    if (rebuiltForUov)
        rebuildListsForUov(lock, shrincsEnabled, sphincsEnabled);

    // Rotate pending and remove expired published lists
    bool good = true;
    // localPublisherList is not processed here. This is because the
    // Validators specified in the local config file do not expire nor do
    // they have a "remaining" section of PublisherList.
    for (auto& [pubKey, collection] : publisherLists_)
    {
        {
            auto& remaining = collection.remaining;
            auto const firstIter = remaining.begin();
            auto iter = firstIter;
            if (iter != remaining.end() && iter->second.validFrom <= closeTime)
            {
                // Find the LAST candidate that is ready to go live.
                for (auto next = std::next(iter);
                     next != remaining.end() && next->second.validFrom <= closeTime;
                     ++iter, ++next)
                {
                    XRPL_ASSERT(
                        std::next(iter) == next,
                        "xrpl::ValidatorList::updateTrusted : sequential "
                        "remaining");
                }
                XRPL_ASSERT(
                    iter != remaining.end(),
                    "xrpl::ValidatorList::updateTrusted : non-end of "
                    "remaining");

                // Rotate the pending list in to current
                auto const sequence = iter->first;
                auto& candidate = iter->second;
                auto& current = collection.current;
                XRPL_ASSERT(
                    candidate.validFrom <= closeTime,
                    "xrpl::ValidatorList::updateTrusted : maximum time");

                auto const oldList = current.list;
                current = std::move(candidate);
                if (collection.status != PublisherStatus::Available)
                    collection.status = PublisherStatus::Available;
                XRPL_ASSERT(
                    current.sequence == sequence,
                    "xrpl::ValidatorList::updateTrusted : sequence match");
                // If the list is expired, remove the validators so they don't
                // get processed in. The expiration check below will do the rest
                // of the work
                if (current.validUntil <= closeTime)
                    current.list.clear();

                updatePublisherList(pubKey, current, oldList, lock);

                // Only broadcast the current, which will consequently only
                // send to peers that don't understand v2, or which are
                // unknown (unlikely). Those that do understand v2 should
                // already have this list and are in the process of
                // switching themselves.
                broadcastBlobs(pubKey, collection, sequence, current.hash, overlay, hashRouter, j_);

                // Erase any candidates that we skipped over, plus this one
                remaining.erase(firstIter, std::next(iter));
            }
        }
        // Remove if expired
        // ValidatorLists specified in the local config file never expire.
        // Hence, the below steps are not relevant for localPublisherList
        if (collection.status == PublisherStatus::Available &&
            collection.current.validUntil <= closeTime)
        {
            removePublisherList(lock, pubKey, PublisherStatus::Expired);
            ops.setUNLBlocked();
        }
        if (collection.status != PublisherStatus::Available)
            good = false;
    }
    if (good)
        ops.clearUNLBlocked();

    TrustChanges trustChanges;

    // A Dilithium key or a uov reference listed in [validators], or the master key of a local
    // token of either type, is trusted only while its amendment is enabled; a publisher's list
    // leaves it out before then.
    // So is a Falcon key while featureQuantumFalcon is not enabled.
    // So is a SHRINCS key while featureQuantumShrincs is not enabled.
    // So is a SLH-DSA key while featureQuantumSphincs is not enabled.
    auto const enabled = [quantumEnabled,
                          uovEnabled,
                          falconEnabled,
                          shrincsEnabled,
                          sphincsEnabled](PublicKey const& key) {
        return validatorMasterKeyEnabled(
            key.slice(), quantumEnabled, uovEnabled, falconEnabled, shrincsEnabled, sphincsEnabled);
    };

    auto it = trustedMasterKeys_.cbegin();
    while (it != trustedMasterKeys_.cend())
    {
        auto const kit = keyListings_.find(*it);
        if (kit == keyListings_.end() ||     //
            kit->second < listThreshold_ ||  //
            !enabled(*it) ||                 //
            validatorManifests_.revoked(*it))
        {
            trustChanges.removed.insert(calcNodeID(*it));
            validatorManifests_.releaseExpandedKey(*it);
            it = trustedMasterKeys_.erase(it);
        }
        else
        {
            XRPL_ASSERT(
                kit->second >= listThreshold_,
                "xrpl::ValidatorList::updateTrusted : count meets threshold");
            ++it;
        }
    }

    JLOG(j_.debug()) << trustedMasterKeys_.size() << " trusted validators "
                     << " remain after removing those no longer eligible";

    JLOG(j_.debug()) << "Re-evaluating " << keyListings_.size()
                     << " listed validators for inclusion in the trusted set";

    for (auto const& val : keyListings_)
    {
        if (val.second >= listThreshold_ && enabled(val.first) &&
            !validatorManifests_.revoked(val.first) && trustedMasterKeys_.emplace(val.first).second)
        {
            trustChanges.added.insert(calcNodeID(val.first));
            // A key trusted again with no new list, such as one QuantumUOV gated, keeps its uov
            // key expanded again: the removal loop released it.
            validatorManifests_.promoteToTrusted(val.first);
        }
    }

    // If there were any changes, we need to update the ephemeral signing
    // keys. The Quantum and QuantumUOV rebuilds can apply a signing-key
    // manifest for a master key that is already trusted, so they update them
    // too.
    if (rebuiltForQuantum || rebuiltForUov || rebuiltForFalcon || !trustChanges.added.empty() ||
        !trustChanges.removed.empty())
    {
        trustedSigningKeys_.clear();

        // trustedMasterKeys_ contain non-revoked manifests only. Hence the
        // manifests must contain a valid signingKey
        for (auto const& k : trustedMasterKeys_)
        {
            std::optional<PublicKey> const signingKey = validatorManifests_.getSigningKey(k);
            XRPL_ASSERT(signingKey, "xrpl::ValidatorList::updateTrusted : found signing key");
            trustedSigningKeys_.insert(
                *signingKey);  // NOLINT(bugprone-unchecked-optional-access) assert above
        }
    }

    JLOG(j_.debug()) << trustedMasterKeys_.size() << "  of " << keyListings_.size()
                     << " listed validators eligible for inclusion in the trusted set";

    auto const unlSize = trustedMasterKeys_.size();
    auto effectiveUnlSize = unlSize;
    auto seenSize = seenValidators.size();
    if (!negativeUNL_.empty())
    {
        for (auto const& k : trustedMasterKeys_)
        {
            if (negativeUNL_.contains(k))
                --effectiveUnlSize;
        }
        HashSet<NodeID> negUnlNodeIDs;
        for (auto const& k : negativeUNL_)
        {
            negUnlNodeIDs.emplace(calcNodeID(k));
        }
        for (auto const& nid : seenValidators)
        {
            if (negUnlNodeIDs.contains(nid))
                --seenSize;
        }
    }
    quorum_ = calculateQuorum(unlSize, effectiveUnlSize, seenSize);

    JLOG(j_.debug()) << "Using quorum of " << quorum_ << " for new set of " << unlSize
                     << " trusted validators (" << trustChanges.added.size() << " added, "
                     << trustChanges.removed.size() << " removed)";

    if (unlSize < quorum_)
    {
        JLOG(j_.warn()) << "New quorum of " << quorum_
                        << " exceeds the number of trusted validators (" << unlSize << ")";
    }

    if ((!publisherLists_.empty() || !localPublisherList_.list.empty()) && unlSize == 0)
    {
        // No validators. Lock down.
        JLOG(j_.warn()) << "No trusted validators available. Locking down UNL: " << unlSize
                        << " trusted validators." << publisherLists_.size()
                        << " publisher lists configured." << localPublisherList_.list.size()
                        << " local static keys configured.";
        ops.setUNLBlocked();
    }

    return trustChanges;
}

HashSet<PublicKey>
ValidatorList::getTrustedMasterKeys() const
{
    std::shared_lock const readLock{mutex_};
    return trustedMasterKeys_;
}

std::size_t
ValidatorList::getListThreshold() const
{
    std::shared_lock const readLock{mutex_};
    return listThreshold_;
}

HashSet<PublicKey>
ValidatorList::getNegativeUNL() const
{
    std::shared_lock const readLock{mutex_};
    return negativeUNL_;
}

void
ValidatorList::setNegativeUNL(HashSet<PublicKey> const& negUnl)
{
    std::scoped_lock const lock{mutex_};
    negativeUNL_ = negUnl;
}

std::vector<std::shared_ptr<STValidation>>
ValidatorList::negativeUNLFilter(std::vector<std::shared_ptr<STValidation>>&& validations) const
{
    // Remove validations that are from validators on the negative UNL.
    auto ret = std::move(validations);

    std::shared_lock readLock{mutex_};
    if (!negativeUNL_.empty())
    {
        ret.erase(
            std::ranges::remove_if(
                ret,
                [&](auto const& v) -> bool {
                    if (auto const masterKey = getTrustedKey(readLock, v->getSignerPublic());
                        masterKey)
                    {
                        return negativeUNL_.contains(*masterKey);
                    }

                    return false;
                })
                .begin(),
            ret.end());
    }

    return ret;
}

}  // namespace xrpl
