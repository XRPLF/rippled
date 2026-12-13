#pragma once

#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Message.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/server/Manifest.h>

#include <boost/thread/shared_mutex.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace protocol {
class TMValidatorListCollection;
}  // namespace protocol

namespace xrpl {

class Overlay;
class HashRouter;
class Message;
class NetworkOPs;
class Peer;
class STValidation;

/* Entries in this enum are ordered by "desirability".
   The "better" dispositions have lower values than the
   "worse" dispositions */
enum class ListDisposition {
    /**
     * List is valid
     */
    Accepted = 0,

    /**
     * List is expired, but has the largest non-pending sequence seen so far
     */
    Expired,

    /**
     * List will be valid in the future
     */
    Pending,

    /**
     * Same sequence as current list
     */
    SameSequence,

    /**
     * Future sequence already seen
     */
    KnownSequence,

    /**
     * Trusted publisher key, but seq is too old
     */
    Stale,

    /**
     * List of a uov publisher, signed by its keys, kept unapplied until
     * QuantumUOV is enabled
     */
    Kept,

    /**
     * List signed by untrusted publisher key
     */
    Untrusted,

    /**
     * List version is not supported
     */
    UnsupportedVersion,

    /**
     * Invalid format or signature
     */
    Invalid,
};

/* Entries in this enum are ordered by "desirability".
   The "better" dispositions have lower values than the
   "worse" dispositions */
enum class PublisherStatus {
    // Publisher has provided a valid file
    Available = 0,

    // Current list is expired without replacement
    Expired,

    // No file seen yet
    Unavailable,

    // Publisher has revoked their manifest key
    Revoked,

};

std::string
to_string(ListDisposition disposition);

/**
 * Changes in trusted nodes after updating validator list
 */
struct TrustChanges
{
    explicit TrustChanges() = default;

    HashSet<NodeID> added;
    HashSet<NodeID> removed;
};

/**
 * Used to represent the information stored in the blobs_v2 Json array
 */
struct ValidatorBlobInfo
{
    // base-64 encoded JSON containing the validator list.
    std::string blob;
    // hex-encoded signature of the blob using the publisher's signing key
    std::string signature;
    // base-64 or hex-encoded manifest containing the publisher's master and
    // signing public keys
    std::optional<std::string> manifest;
};

/**
 * Trusted Validators List
 * -----------------------
 *
 * Xrpld accepts ledger proposals and validations from trusted validator
 * nodes. A ledger is considered fully-validated once the number of received
 * trusted validations for a ledger meets or exceeds a quorum value.
 *
 * This class manages the set of validation public keys the local xrpld node
 * trusts. The list of trusted keys is populated using the keys listed in the
 * configuration file as well as lists signed by trusted publishers. The
 * trusted publisher public keys are specified in the config.
 *
 * New lists are expected to include the following data:
 *
 * @li @c "blob": Base64-encoded JSON string containing a @c "sequence", @c
 *     "validFrom", @c "validUntil", and @c "validators" field. @c "validFrom"
 *     contains the XRPL timestamp (seconds since January 1st, 2000 (00:00
 *     UTC)) for when the list becomes valid. @c "validUntil" contains the
 *     XRPL timestamp for when the list expires. @c "validators" contains
 *     an array of objects with a @c "validation_public_key" and optional
 *     @c "manifest" field. @c "validation_public_key" should be the
 *     hex-encoded master public key. @c "manifest" should be the
 *     base64-encoded validator manifest.
 *
 * @li @c "manifest": Base64-encoded serialization of a manifest containing the
 *     publisher's master and signing public keys.
 *
 * @li @c "signature": Hex-encoded signature of the blob using the publisher's
 *     signing key.
 *
 * @li @c "version": 1
 *
 * Individual validator lists are stored separately by publisher. The number of
 * lists on which a validator's public key appears is also tracked.
 *
 * The list of trusted validation public keys is reset at the start of each
 * consensus round to take into account the latest known lists as well as the
 * set of validators from whom validations are being received. Listed
 * validation public keys are shuffled and then sorted by the number of lists
 * they appear on. (The shuffling makes the order/rank of validators with the
 * same number of listings non-deterministic.) A quorum value is calculated for
 * the new trusted validator list. If there is only one list, all listed keys
 * are trusted. Otherwise, the trusted list size is set to 125% of the quorum.
 */
class ValidatorList
{
    struct PublisherList
    {
        explicit PublisherList() = default;

        std::vector<PublicKey> list;
        std::vector<std::string> manifests;
        std::size_t sequence{};
        TimeKeeper::time_point validFrom;
        TimeKeeper::time_point validUntil;
        std::string siteUri;
        // base-64 encoded JSON containing the validator list.
        std::string rawBlob;
        // hex-encoded signature of the blob using the publisher's signing key
        std::string rawSignature;
        // base-64 or hex-encoded manifest containing the publisher's master and
        // signing public keys
        std::optional<std::string> rawManifest;
        UInt256 hash;
    };

    struct PublisherListCollection
    {
        PublisherStatus status = PublisherStatus::Unavailable;
        /*
        The `current` VL is the one which
         1. Has the largest sequence number that
         2. Has ever been effective (the effective date is absent or in the
            past).
        If this VL has expired, all VLs with previous sequence numbers
        will also be considered expired, and thus there will be no valid VL
        until one with a larger sequence number becomes effective. This is to
        prevent allowing old VLs to reactivate.
        */
        PublisherList current;
        /*
        The `remaining` list holds any relevant VLs which have a larger sequence
        number than current. By definition they will all have an effective date
        in the future. Relevancy will be determined by sorting the VLs by
        sequence number, then iterating over the list and removing any VLs for
        which the following VL (ignoring gaps) has the same or earlier effective
        date.
        */
        std::map<std::size_t, PublisherList> remaining;
        std::optional<std::size_t> maxSequence;
        // The hash of the full set if sent in a single message
        UInt256 fullHash;
        std::string rawManifest;
        std::uint32_t rawVersion = 0;
    };

    ManifestCache& validatorManifests_;
    ManifestCache& publisherManifests_;
    TimeKeeper& timeKeeper_;
    std::filesystem::path const dataPath_;
    beast::Journal const j_;
    std::shared_mutex mutable mutex_;
    using ScopedLock = std::scoped_lock<decltype(mutex_)>;
    using SharedLock = std::shared_lock<decltype(mutex_)>;

    std::atomic<std::size_t> quorum_;
    std::optional<std::size_t> minimumQuorum_;

    // Published lists stored by publisher master public key
    HashMap<PublicKey, PublisherListCollection> publisherLists_;

    // Listed master public keys with the number of lists they appear on
    HashMap<PublicKey, std::size_t> keyListings_;

    // The current list of trusted master keys
    HashSet<PublicKey> trustedMasterKeys_;

    // Minimum number of lists on which a trusted validator must appear on
    std::size_t listThreshold_{1};

    // Set by the first updateTrusted call that reports featureQuantum enabled. From then on lists
    // are parsed with Quantum enabled whatever rules applyLists receives: the fetch and peer paths
    // pass getValidatedRules(), which can lag the ledger, and an amendment never turns off.
    bool quantumListsRebuilt_ = false;

    // The same as quantumListsRebuilt_, for featureQuantumFalcon and Falcon keys.
    bool falconListsRebuilt_ = false;

    // Set by the first updateTrusted call that reports QuantumUOV enabled. From then on a list
    // whose publisher manifest has a uov key is accepted whatever rules applyLists receives: the
    // fetch and peer paths pass getValidatedRules(), which can lag the ledger, and an amendment
    // never turns off.
    bool uovListsRebuilt_ = false;

    // Whether the rules the last applyLists call received enable featurePasskey: a P-256 key in a
    // list is accepted only then, as xrplf/p256 has it. The rebuild paths reuse it.
    bool passkeyListsEnabled_ = false;

    // A list from a publisher whose manifest has a uov key, received before QuantumUOV was enabled:
    // the arguments applyList received.
    struct KeptList
    {
        std::string globalManifest;
        std::optional<std::string> localManifest;
        std::string blob;
        std::string signature;
        std::uint32_t version = 0;
        std::string siteUri;
        std::optional<UInt256> hash;
    };

    // The lists kept for each configured uov publisher, lowest sequence first, at most
    // kMaxSupportedBlobs each: those with the highest sequences. rebuildListsForUov applies them.
    HashMap<PublicKey, std::vector<KeptList>> keptUovLists_;

    // The current list of trusted signing keys. For those validators using
    // a manifest, the signing key is the ephemeral key. For the ones using
    // a seed, the signing key is the same as the master key.
    HashSet<PublicKey> trustedSigningKeys_;

    std::optional<PublicKey> localPubKey_;

    // The below variable contains the Publisher list specified in the local
    // config file under the title of [validators]. This list is not associated
    // with the masterKey of any publisher.

    // Apropos PublisherListCollection fields, localPublisherList does not
    // have any "remaining" manifests. It is assumed to be perennially
    // "available". The "validUntil" field is set to the highest possible
    // value of the field, hence this list is always valid.
    PublisherList localPublisherList_;

    // The master public keys of the current negative UNL
    HashSet<PublicKey> negativeUNL_;

    // Currently supported versions of publisher list format
    static constexpr std::uint32_t kSupportedListVersions[]{1, 2};
    // In the initial release, to prevent potential abuse and attacks, any VL
    // collection with more than 5 entries will be considered malformed.
    static constexpr std::size_t kMaxSupportedBlobs = 5;
    // Prefix of the file name used to store cache files.
    static std::string const kFilePrefix;

public:
    ValidatorList(
        ManifestCache& validatorManifests,
        ManifestCache& publisherManifests,
        TimeKeeper& timeKeeper,
        std::string const& databasePath,
        beast::Journal j,
        std::optional<std::size_t> minimumQuorum = std::nullopt);
    ~ValidatorList() = default;

    /**
     * Describes the result of processing a Validator List (UNL),
     * including some of the information from the list which can
     * be used by the caller to know which list publisher is
     * involved.
     */
    struct PublisherListStats
    {
        explicit PublisherListStats() = default;
        explicit PublisherListStats(ListDisposition d);
        PublisherListStats(ListDisposition d, PublicKey key, PublisherStatus stat, std::size_t seq);

        [[nodiscard]] ListDisposition
        bestDisposition() const;
        [[nodiscard]] ListDisposition
        worstDisposition() const;
        void
        mergeDispositions(PublisherListStats const& src);

        // Tracks the dispositions of each processed list and how many times it
        // occurred
        std::map<ListDisposition, std::size_t> dispositions;
        std::optional<PublicKey> publisherKey;
        PublisherStatus status = PublisherStatus::Unavailable;
        std::size_t sequence = 0;
    };

    struct MessageWithHash
    {
        explicit MessageWithHash() = default;
        explicit MessageWithHash(
            std::shared_ptr<Message> const& message,
            UInt256 hash,
            std::size_t num);
        std::shared_ptr<Message> message;
        UInt256 hash;
        std::size_t numVLs = 0;
    };

    /**
     * Load configured trusted keys.
     *
     * @param localSigningKey This node's validation public key
     *
     * @param configKeys List of trusted keys from config. Each entry
     * consists of a base58 encoded validation public key, optionally followed
     * by a comment.
     *
     * @param publisherKeys List of trusted publisher public keys. Each
     * entry contains a base58 encoded account public key.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     *
     * @return `false` if an entry is invalid or unparsable
     */
    bool
    load(
        std::optional<PublicKey> const& localSigningKey,
        std::vector<std::string> const& configKeys,
        std::vector<std::string> const& publisherKeys,
        std::optional<std::size_t> listThreshold = {});

    /**
     * Pull the blob/signature/manifest information out of the appropriate Json
     * body fields depending on the version.
     *
     * @return An empty vector indicates malformed Json.
     */
    static std::vector<ValidatorBlobInfo>
    parseBlobs(std::uint32_t version, json::Value const& body);

    static std::vector<ValidatorBlobInfo>
    parseBlobs(protocol::TMValidatorListCollection const& body);

    static void
    sendValidatorList(
        Peer& peer,
        std::uint64_t peerSequence,
        PublicKey const& publisherKey,
        std::size_t maxSequence,
        std::uint32_t rawVersion,
        std::string const& rawManifest,
        std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
        HashRouter& hashRouter,
        beast::Journal j);

    [[nodiscard]] static std::pair<std::size_t, std::size_t>
    buildValidatorListMessages(
        std::uint64_t peerSequence,
        std::size_t maxSequence,
        std::uint32_t rawVersion,
        std::string const& rawManifest,
        std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
        std::vector<MessageWithHash>& messages,
        std::size_t maxSize = kMaximumMessageSize);

    /**
     * Apply multiple published lists of public keys, then broadcast it to all
     * peers that have not seen it or sent it.
     *
     * @param manifest base64-encoded publisher key manifest
     *
     * @param version Version of published list format
     *
     * @param blobs Vector of BlobInfos representing one or more encoded
     *     validator lists and signatures (and optional manifests)
     *
     * @param siteUri Uri of the site from which the list was validated
     *
     * @param hash Hash of the data parameters
     *
     * @param overlay Overlay object which will handle sending the message
     *
     * @param hashRouter HashRouter object which will determine which
     *     peers not to send to
     *
     * @param networkOPs NetworkOPs object which will be informed if there
     *     is a valid VL
     *
     * @return `ListDisposition::Accepted`, plus some of the publisher
     *     information, if list was successfully applied
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    PublisherListStats
    applyListsAndBroadcast(
        Rules const& rules,
        std::string const& manifest,
        std::uint32_t version,
        std::vector<ValidatorBlobInfo> const& blobs,
        std::string siteUri,
        UInt256 const& hash,
        Overlay& overlay,
        HashRouter& hashRouter,
        NetworkOPs& networkOPs);

    /**
     * Apply multiple published lists of public keys.
     *
     * @param manifest base64-encoded publisher key manifest
     *
     * @param version Version of published list format
     *
     * @param blobs Vector of BlobInfos representing one or more encoded
     * validator lists and signatures (and optional manifests)
     *
     * @param siteUri Uri of the site from which the list was validated
     *
     * @param hash Optional hash of the data parameters
     *
     * @return `ListDisposition::Accepted`, plus some of the publisher
     * information, if list was successfully applied
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    PublisherListStats
    applyLists(
        Rules const& rules,
        std::string const& manifest,
        std::uint32_t version,
        std::vector<ValidatorBlobInfo> const& blobs,
        std::string siteUri,
        std::optional<UInt256> const& hash = {});

    /**
     * Attempt to read previously stored list files. Expected to only be
     * called when loading from URL fails.
     *
     * @return A list of valid file:// URLs, if any.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::vector<std::string>
    loadLists();

    /**
     * Update trusted nodes
     *
     * Reset the trusted nodes based on latest manifests, received validations,
     * and lists.
     *
     * @param seenValidators Set of NodeIDs of validators that have signed
     * recently received validations
     *
     * @param closeTime close time of the ledger the round builds on
     *
     * @param ops network operations, told when the lists block or unblock the UNL
     *
     * @param overlay overlay that relays a pending list when it becomes current
     *
     * @param hashRouter router that suppresses a relayed list
     *
     * @param quantumEnabled whether featureQuantum is enabled in that ledger; the first call that
     * passes true re-parses the stored lists, whose Dilithium entries were dropped before
     * @param uovEnabled whether QuantumUOV is enabled in that ledger; the first call
     * that passes true applies the lists kept from publishers with a uov key
     * @param falconEnabled whether featureQuantumFalcon is enabled in that ledger; the first call
     * that passes true re-parses the stored lists, whose Falcon entries were dropped before
     * @param shrincsEnabled whether featureQuantumShrincs is enabled in that ledger; the stored
     * lists that the Quantum, Falcon and QuantumUOV rebuilds parse again take SHRINCS entries
     * with it
     * @param sphincsEnabled whether featureQuantumSphincs is enabled in that ledger; the stored
     * lists that the Quantum, Falcon and QuantumUOV rebuilds parse again take SLH-DSA entries
     * with it
     *
     * @return TrustedKeyChanges instance with newly trusted or untrusted
     * node identities.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    TrustChanges
    updateTrusted(
        HashSet<NodeID> const& seenValidators,
        NetClock::time_point closeTime,
        NetworkOPs& ops,
        Overlay& overlay,
        HashRouter& hashRouter,
        bool quantumEnabled = false,
        bool uovEnabled = false,
        bool falconEnabled = false,
        bool shrincsEnabled = false,
        bool sphincsEnabled = false);

    /**
     * Get quorum value for current trusted key set
     *
     * The quorum is the minimum number of validations needed for a ledger to
     * be fully validated. It can change when the set of trusted validation
     * keys is updated (at the start of each consensus round) and primarily
     * depends on the number of trusted keys.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     *
     * @return quorum value
     */
    std::size_t
    quorum() const
    {
        return quorum_;
    }

    /**
     * Returns `true` if public key is trusted
     *
     * @param identity Validation public key
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    bool
    trusted(PublicKey const& identity) const;

    /**
     * Returns `true` if public key is included on any lists
     *
     * @param identity Validation public key
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    bool
    listed(PublicKey const& identity) const;

    /**
     * Returns master public key if public key is trusted
     *
     * @param identity Validation public key
     *
     * @return `std::nullopt` if key is not trusted
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<PublicKey>
    getTrustedKey(PublicKey const& identity) const;

    /**
     * Returns listed master public if public key is included on any lists
     *
     * @param identity Validation public key
     *
     * @return `std::nullopt` if key is not listed
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<PublicKey>
    getListedKey(PublicKey const& identity) const;

    /**
     * Returns `true` if public key is a trusted publisher
     *
     * @param identity Publisher public key
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    bool
    trustedPublisher(PublicKey const& identity) const;

    /**
     * This function returns the local validator public key
     * or a std::nullopt
     *
     *    @par Thread Safety
     *
     *    May be called concurrently
     */
    std::optional<PublicKey>
    localPublicKey() const;

    /**
     * Invokes the callback once for every listed validation public key.
     *
     * @note Undefined behavior results when calling ValidatorList members from
     * within the callback
     *
     * The arguments passed into the lambda are:
     *
     * @li The validation public key
     *
     * @li A boolean indicating whether this is a trusted key
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    forEachListed(std::function<void(PublicKey const&, bool)> func) const;

    /**
     * Invokes the callback once for every available publisher list's raw
     * data members
     *
     * @note Undefined behavior results when calling ValidatorList members
     * from within the callback
     *
     * The arguments passed into the lambda are:
     *
     * @li The raw manifest string
     *
     * @li The raw "blob" string containing the values for the validator list
     *
     * @li The signature string used to sign the blob
     *
     * @li The version number
     *
     * @li The `PublicKey` of the blob signer (matches the value from
     *     [validator_list_keys])
     *
     * @li The sequence number of the "blob"
     *
     * @li The precomputed hash of the original / raw elements
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    forEachAvailable(
        std::function<void(
            std::string const& manifest,
            std::uint32_t version,
            std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
            PublicKey const& pubKey,
            std::size_t maxSequence,
            UInt256 const& hash)> func) const;

    /**
     * Returns the current valid list for the given publisher key,
     * if available, as a Json object.
     */
    std::optional<json::Value>
    getAvailable(std::string_view pubKey, std::optional<std::uint32_t> forceVersion = {});

    /**
     * Return the number of configured validator list sites.
     */
    std::size_t
    count() const;

    /**
     * Return the time when the validator list will expire
     *
     * @note This may be a time in the past if a published list has not
     * been updated since its validUntil. It will be std::nullopt if any
     * configured published list has not been fetched.
     *
     * @par Thread Safety
     * May be called concurrently
     */
    std::optional<TimeKeeper::time_point>
    expires() const;

    /**
     * Return a JSON representation of the state of the validator list
     *
     * @par Thread Safety
     * May be called concurrently
     */
    json::Value
    getJson() const;

    using QuorumKeys = std::pair<std::size_t const, HashSet<PublicKey>>;
    /**
     * Get the quorum and all of the trusted keys.
     *
     * @return quorum and keys.
     */
    QuorumKeys
    getQuorumKeys() const
    {
        SharedLock const readLock{mutex_};
        return {quorum_, trustedSigningKeys_};
    }

    /**
     * get the trusted master public keys
     * @return the public keys
     */
    HashSet<PublicKey>
    getTrustedMasterKeys() const;

    /**
     * get the validator list threshold
     * @return the threshold
     */
    std::size_t
    getListThreshold() const;

    /**
     * get the master public keys of Negative UNL validators
     * @return the master public keys
     */
    HashSet<PublicKey>
    getNegativeUNL() const;

    /**
     * set the Negative UNL with validators' master public keys
     * @param negUnl the public keys
     */
    void
    setNegativeUNL(HashSet<PublicKey> const& negUnl);

    /**
     * Remove validations that are from validators on the negative UNL.
     *
     * @param validations  the validations to filter
     * @return a filtered copy of the validations
     */
    std::vector<std::shared_ptr<STValidation>>
    negativeUNLFilter(std::vector<std::shared_ptr<STValidation>>&& validations) const;

private:
    /**
     * Return the number of configured validator list sites.
     */
    std::size_t
    count(SharedLock const&) const;

    /**
     * Returns `true` if public key is trusted
     *
     * @param identity Validation public key
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    bool
    trusted(SharedLock const&, PublicKey const& identity) const;

    /**
     * Returns master public key if public key is trusted
     *
     * @param identity Validation public key
     *
     * @return `std::nullopt` if key is not trusted
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<PublicKey>
    getTrustedKey(SharedLock const&, PublicKey const& identity) const;

    /**
     * Return the time when the validator list will expire
     *
     * @note This may be a time in the past if a published list has not
     * been updated since its expiration. It will be std::nullopt if any
     * configured published list has not been fetched.
     *
     * @par Thread Safety
     * May be called concurrently
     */
    std::optional<TimeKeeper::time_point>
    expires(SharedLock const&) const;

    /**
     * Apply published list of public keys
     *
     * @param manifest base64-encoded publisher key manifest
     *
     * @param blob base64-encoded json containing published validator list
     *
     * @param signature Signature of the decoded blob
     *
     * @param version Version of published list format
     *
     * @param siteUri Uri of the site from which the list was validated
     *
     * @param hash Optional hash of the data parameters.
     *     Defaults to uninitialized
     *
     * @param quantum Whether a Dilithium key is accepted, in the publisher manifest and in the
     *     list's entries
     *
     * @param uov Whether a publisher manifest with a uov key is accepted; without it the list is
     *     kept for rebuildListsForUov
     *
     * @param falcon Whether a Falcon key is accepted, in the publisher manifest and in the
     *     list's entries
     *
     * @param shrincs Whether a SHRINCS key is accepted, in the publisher manifest and in the
     *     list's entries
     *
     * @param sphincs Whether a SLH-DSA key is accepted, in the publisher manifest and in the
     *     list's entries
     *
     * @return `ListDisposition::Accepted`, plus some of the publisher
     *     information, if list was successfully applied
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    PublisherListStats
    applyList(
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
        ScopedLock const&);

    // applyLists with the mutex held and the key types the lists are parsed with.
    PublisherListStats
    applyLists(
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
        ScopedLock const& lock);

    // Keeps a list whose publisher manifest `m` has a uov key, received before QuantumUOV was
    // enabled, when `m` names a configured publisher and verifies and the list's signature
    // verifies by its signing key. Returns `ListDisposition::Kept` for a kept list, `Untrusted`
    // for a publisher not configured, and `Invalid` for a list its keys did not sign.
    PublisherListStats
    keepUovList(Manifest const& m, KeptList kept, ScopedLock const&);

    // Applies the lists keepUovList kept, as if they were received now, and sets uovListsRebuilt_.
    // A SHRINCS key is accepted when `shrincs` is true.
    // A SLH-DSA key is accepted when `sphincs` is true.
    void
    rebuildListsForUov(ScopedLock const& lock, bool shrincs, bool sphincs);

    // This function updates the keyListings_ counts for all the trusted
    // master keys
    void
    updatePublisherList(
        PublicKey const& pubKey,
        PublisherList const& current,
        std::vector<PublicKey> const& oldList,
        ScopedLock const&);

    // Re-parses each available, unexpired publisher's current and pending lists from their stored
    // blobs with featureQuantum enabled, applies the current lists, and sets quantumListsRebuilt_.
    // A uov reference in a list is accepted as it was before the rebuild: uovListsRebuilt_.
    // A SHRINCS key is accepted when `shrincs` is true.
    // A SLH-DSA key is accepted when `sphincs` is true.
    void
    rebuildListsForQuantum(
        ScopedLock const& lock,
        NetClock::time_point closeTime,
        bool shrincs,
        bool sphincs);

    // Re-parses the stored lists as rebuildListsForQuantum does, with featureQuantumFalcon
    // enabled, and sets falconListsRebuilt_.
    void
    rebuildListsForFalcon(
        ScopedLock const& lock,
        NetClock::time_point closeTime,
        bool shrincs,
        bool sphincs);

    static void
    buildBlobInfos(
        std::map<std::size_t, ValidatorBlobInfo>& blobInfos,
        PublisherListCollection const& lists);

    static std::map<std::size_t, ValidatorBlobInfo>
    buildBlobInfos(PublisherListCollection const& lists);

    static void
    broadcastBlobs(
        PublicKey const& publisherKey,
        PublisherListCollection const& lists,
        std::size_t maxSequence,
        UInt256 const& hash,
        Overlay& overlay,
        HashRouter& hashRouter,
        beast::Journal j);

    static void
    sendValidatorList(
        Peer& peer,
        std::uint64_t peerSequence,
        PublicKey const& publisherKey,
        std::size_t maxSequence,
        std::uint32_t rawVersion,
        std::string const& rawManifest,
        std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
        std::vector<MessageWithHash>& messages,
        HashRouter& hashRouter,
        beast::Journal j);

    /**
     * Get the filename used for caching UNLs
     */
    std::filesystem::path
    getCacheFileName(ScopedLock const&, PublicKey const& pubKey) const;

    /**
     * Build a Json representation of the collection, suitable for
     * writing to a cache file, or serving to a /vl/ query
     */
    static json::Value
    buildFileData(
        std::string const& pubKey,
        PublisherListCollection const& pubCollection,
        beast::Journal j);

    /**
     * Build a Json representation of the collection, suitable for
     * writing to a cache file, or serving to a /vl/ query
     */
    static json::Value
    buildFileData(
        std::string const& pubKey,
        PublisherListCollection const& pubCollection,
        std::optional<std::uint32_t> forceVersion,
        beast::Journal j);

    template <class Hasher>
    friend void
    hash_append(Hasher& h, PublisherListCollection pl)
    {
        using beast::hash_append;
        hash_append(h, pl.rawManifest, buildBlobInfos(pl), pl.rawVersion);
    }

    /**
     * Write a JSON UNL to a cache file
     */
    void
    cacheValidatorFile(ScopedLock const& lock, PublicKey const& pubKey) const;

    /**
     * Check response for trusted valid published list
     *
     * @return `ListDisposition::Accepted` if list can be applied
     *
     * @par Thread Safety
     *
     * Calling public member function is expected to lock mutex
     */
    std::pair<ListDisposition, std::optional<PublicKey>>
    verify(
        ScopedLock const&,
        json::Value& list,
        Manifest manifest,
        std::string const& blob,
        std::string const& signature);

    /**
     * Stop trusting publisher's list of keys.
     *
     * @param publisherKey Publisher public key
     *
     * @return `false` if key was not trusted
     *
     * @par Thread Safety
     *
     * Calling public member function is expected to lock mutex
     */
    bool
    removePublisherList(ScopedLock const&, PublicKey const& publisherKey, PublisherStatus reason);

    /**
     * Return quorum for trusted validator set
     *
     * @param unlSize Number of trusted validator keys
     *
     * @param effectiveUnlSize Number of trusted validator keys that are not in
     * the NegativeUNL
     *
     * @param seenSize Number of trusted validators that have signed
     * recently received validations
     */
    std::size_t
    calculateQuorum(std::size_t unlSize, std::size_t effectiveUnlSize, std::size_t seenSize);
};

// hashing helpers
template <class Hasher>
void
hash_append(Hasher& h, ValidatorBlobInfo const& blobInfo)
{
    using beast::hash_append;
    hash_append(h, blobInfo.blob, blobInfo.signature);
    if (blobInfo.manifest)
    {
        hash_append(h, *blobInfo.manifest);
    }
}

template <class Hasher>
void
hash_append(Hasher& h, std::vector<ValidatorBlobInfo> const& blobs)
{
    for (auto const& item : blobs)
        hash_append(h, item);
}

template <class Hasher>
void
hash_append(Hasher& h, std::map<std::size_t, ValidatorBlobInfo> const& blobs)
{
    for (auto const& [_, item] : blobs)
    {
        (void)_;
        hash_append(h, item);
    }
}

}  // namespace xrpl

namespace protocol {

template <class Hasher>
void
hash_append(Hasher& h, TMValidatorListCollection const& msg)
{
    using beast::hash_append;
    hash_append(h, msg.manifest(), xrpl::ValidatorList::parseBlobs(msg), msg.version());
}

}  // namespace protocol
