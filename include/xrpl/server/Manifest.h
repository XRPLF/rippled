#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl {

struct Keylet;
class STLedgerEntry;
class STObject;

/*
    Validator key manifests
    -----------------------

    Suppose the secret keys installed on an XRPL validator are compromised. Not
    only do you have to generate and install new key pairs on each validator,
    EVERY xrpld needs to have its config updated with the new public keys, and
    is vulnerable to forged validation signatures until this is done.  The
    solution is a new layer of indirection: A master secret key under
    restrictive access control is used to sign a "manifest": essentially, a
    certificate including the master public key, an ephemeral public key for
    verifying validations (which will be signed by its secret counterpart), a
    sequence number, and a digital signature.

    The manifest has two serialized forms: one which includes the digital
    signature and one which doesn't.  There is an obvious causal dependency
    relationship between the (latter) form with no signature, the signature
    of that form, and the (former) form which includes that signature.  In
    other words, a message can't contain a signature of itself.  The code
    below stores a serialized manifest which includes the signature, and
    dynamically generates the signatureless form when it needs to verify
    the signature.

    An instance of ManifestCache stores, for each known validator, (a) its
    master public key, and (b) the most senior of all valid manifests it has
    seen for that validator, if any.  On startup, the [validator_token] config
    entry (which contains the manifest for this validator) is decoded and
    added to the manifest cache.  Other manifests are added as "gossip"
    received from xrpld peers, including ones for validators this node does not
    trust. Manifests for untrusted validators are capped (kMaxUntrustedCount)
    so peer gossip cannot grow the cache without bound; trusted validators are
    not capped. Entries are never evicted, so a stored revocation is permanent.

    When an ephemeral key is compromised, a new signing key pair is created,
    along with a new manifest vouching for it (with a higher sequence number),
    signed by the master key.  When an xrpld peer receives the new manifest,
    it verifies it with the master key and (assuming it's valid) discards the
    old ephemeral key and stores the new one.  If the master key itself gets
    compromised, a manifest with sequence number 0xFFFFFFFF will supersede a
    prior manifest and discard any existing ephemeral key without storing a
    new one.  These revocation manifests are loaded from the
    [validator_key_revocation] config entry as well as received as gossip from
    peers.  Since no further manifests for this master key will be accepted
    (since no higher sequence number is possible), and no signing key is on
    record, no validations will be accepted from the compromised validator.
*/

//------------------------------------------------------------------------------

struct Manifest
{
    /**
     * The manifest in serialized form.
     */
    std::string serialized;

    /**
     * The master key associated with this manifest.
     */
    PublicKey masterKey;

    /**
     * The ephemeral key associated with this manifest.
     */
    // A revoked manifest does not have a signingKey
    // This field is specified as "optional" in manifestFormat's
    // SOTemplate
    std::optional<PublicKey> signingKey;

    /**
     * The sequence number of this manifest.
     */
    std::uint32_t sequence = 0;

    /**
     * The domain, if one was specified in the manifest; empty otherwise.
     */
    std::string domain;

    Manifest() = delete;

    Manifest(
        std::string serialized,
        PublicKey const& masterKey,
        std::optional<PublicKey> const& signingKey,
        std::uint32_t seq,
        std::string domain)
        : serialized(std::move(serialized))
        , masterKey(masterKey)
        , signingKey(signingKey)
        , sequence(seq)
        , domain(std::move(domain))
    {
    }

    Manifest(Manifest const& other) = delete;
    Manifest&
    operator=(Manifest const& other) = delete;
    Manifest(Manifest&& other) = default;
    Manifest&
    operator=(Manifest&& other) = default;

    /**
     * Returns `true` if manifest signature is valid
     */
    [[nodiscard]] bool
    verify() const;

    /**
     * Returns hash of serialized manifest data
     */
    [[nodiscard]] UInt256
    hash() const;

    /**
     * Returns `true` if manifest revokes master key
     */
    // The maximum possible sequence number means that the master key has
    // been revoked
    static bool
    revoked(std::uint32_t sequence);

    /**
     * Returns `true` if manifest revokes master key
     */
    [[nodiscard]] bool
    revoked() const;

    /**
     * Returns manifest signature
     */
    [[nodiscard]] std::optional<Blob>
    getSignature() const;

    /**
     * Returns manifest master key signature
     */
    [[nodiscard]] Blob
    getMasterSignature() const;
};

/**
 * Format the specified manifest to a string for debugging purposes.
 */
std::string
to_string(Manifest const& m);

namespace detail {

/**
 * The size of the length prefix of a variable-length field.
 *
 * @param bodyBytes The size of the field body.
 * @return The size of the prefix in bytes.
 */
[[nodiscard]] constexpr std::size_t
lengthPrefixBytes(std::size_t bodyBytes)
{
    if (bodyBytes <= Serializer::kMaxValueOfLengthFor1ByteHeader)
        return 1;
    if (bodyBytes <= Serializer::kMaxValueOfLengthFor2ByteHeader)
        return 2;
    return 3;
}

}  // namespace detail

/**
 * Largest a valid manifest can be, in decoded bytes.
 *
 *   A manifest has a fixed set of fields. Each is serialized as a field header
 *   (1-2 bytes), an optional length prefix (1 byte up to 192 bytes of body,
 *   2 bytes up to 12480), and the field body. Taking every field at its
 *   largest gives the maximum, so anything larger cannot be a valid manifest.
 *   The largest public key and the largest signature are those of the
 *   algorithms in `enabled`. With the algorithms that need no amendment:
 *
 *       Field                 header + length + body = bytes
 *       sfVersion   (U16)        2          0     2     4
 *       sfSequence  (U32)        1          0     4     5
 *       sfPublicKey (33)         1          1    33    35
 *       sfSigningPubKey (33)     1          1    33    35
 *       sfSignature (72)         1          1    72    74
 *       sfMasterSignature (72)   2          1    72    75
 *       sfDomain    (128)        1          1   128   130
 *                                                    -----
 *                                                      358
 *
 *   With every algorithm of this build, a dilithium master and signing key
 *   (1312 bytes each) with dilithium signatures (2420 bytes each):
 *
 *       Field                    header + length + body = bytes
 *       sfVersion   (U16)           2          0      2      4
 *       sfSequence  (U32)           1          0      4      5
 *       sfPublicKey (1312)          1          2   1312   1315
 *       sfSigningPubKey (1312)      1          2   1312   1315
 *       sfSignature (2420)          1          2   2420   2423
 *       sfMasterSignature (2420)    2          2   2420   2424
 *       sfDomain    (128)           1          1    128    130
 *                                                        -----
 *                                                         7616
 *
 * @param enabled The algorithms a key of the manifest can have.
 * @return The size in bytes.
 */
[[nodiscard]] constexpr std::size_t
maxManifestBytes(EnabledAlgorithms enabled)
{
    auto const publicKey = maxPublicKeySize(enabled);
    auto const signature = maxSignatureSize(enabled);
    auto const publicKeyField = 1 + detail::lengthPrefixBytes(publicKey) + publicKey;
    auto const signaturePrefix = detail::lengthPrefixBytes(signature);
    return 4 + 5 + (2 * publicKeyField) + (1 + signaturePrefix + signature) +
        (2 + signaturePrefix + signature) + 130;
}

static_assert(maxManifestBytes(EnabledAlgorithms::alwaysEnabled()) == 358);
static_assert(maxManifestBytes(EnabledAlgorithms::compiled()) == 7616);

/**
 * Default number of untrusted manifests to store in cache and allowed
 * in one Manifest message.
 *
 * Bounds unlisted validators two ways. In the cache, a manifest for a
 * brand-new unlisted key is rejected once this many are held, so peer gossip
 * cannot grow the cache without end. In a TMManifests message, this many are
 * sent and processed, so a peer sending its whole cache cannot force unbounded
 * work.
 *
 * Operators can override this with `[overlay] max_untrusted_count`. Both users
 * read the configured value and fall back to this default.
 */
constexpr std::size_t kMaxUntrustedCount = 300;

/**
 * Default number of trusted manifests allowed in a Manifest message.
 * Not used atm while creating the message, but used to calculate the higher limit on
 * received message size. Introduced to maintain consistency. Future implementation
 * will use this limit.
 *
 * Trusted manifests are never dropped: every one this node holds is sent, and
 * every one received is processed, since dropping one would delay a validator
 * key rotation. This count only sizes the largest message accepted, so it must
 * stay above any realistic validator list. Cap can be increased in the config
 * file if messages get rejected with actual trusted manifest count crossing
 * configured(or else default) value.
 * Operators can override this with `[overlay] max_trusted_count`.
 */
constexpr std::size_t kMaxTrustedCount = 300;

/**
 * Number of untrusted manifests to store in cache and allowed
 * in one Manifest message..
 *
 * Returns the operator's override when one is configured, otherwise
 * @ref kMaxUntrustedCount. Config stores an override rather than the default
 * itself because the core module cannot depend on this module.
 *
 * @param configured The value from `[overlay] max_untrusted_count`, or
 *     `std::nullopt` when the operator did not set it.
 */
constexpr std::size_t
untrustedManifestCount(std::optional<std::size_t> const& configured)
{
    return configured.value_or(kMaxUntrustedCount);
}

/**
 * Number of trusted manifests allowed in a Manifest message.
 *
 * Not a cap on how many are sent or processed; see @ref kMaxTrustedCount.
 * but used to calculate the higher limit on received message size.
 *
 * @param configured The value from `[overlay] max_trusted_count`, or
 *     `std::nullopt` when the operator did not set it.
 */
constexpr std::size_t
trustedManifestCount(std::optional<std::size_t> const& configured)
{
    return configured.value_or(kMaxTrustedCount);
}

/**
 * Constructs Manifest from serialized string
 *
 * @param s Serialized manifest string
 * @param enabled The algorithms a key of the manifest can have
 *
 * @return `std::nullopt` if string is invalid
 *
 * @note This does not verify manifest signatures.
 * `Manifest::verify` should be called after constructing manifest.
 */
/** @{ */
std::optional<Manifest>
deserializeManifest(Slice s, beast::Journal journal);

inline std::optional<Manifest>
deserializeManifest(
    std::string const& s,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()))
{
    return deserializeManifest(makeSlice(s), journal);
}

template <class T>
std::optional<Manifest>
deserializeManifest(
    std::vector<T> const& v,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()))
    requires(std::is_same_v<T, char> || std::is_same_v<T, unsigned char>)
{
    return deserializeManifest(makeSlice(v), journal);
}

/**
 * Constructs Manifest from an STObject holding its fields.
 *
 * @param st The manifest object, as carried in sfManifest
 * @param journal Journal for logging
 *
 * @return `std::nullopt` if the object is not a valid manifest
 */
std::optional<Manifest>
deserializeManifest(
    STObject const& st,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()));
/** @} */

inline bool
operator==(Manifest const& lhs, Manifest const& rhs)
{
    // In theory, comparing the two serialized strings should be
    // sufficient.
    return lhs.sequence == rhs.sequence && lhs.masterKey == rhs.masterKey &&
        lhs.signingKey == rhs.signingKey && lhs.domain == rhs.domain &&
        lhs.serialized == rhs.serialized;
}

struct ValidatorToken
{
    std::string manifest;
    SecretKey validationSecret;
};

std::optional<ValidatorToken>
loadValidatorToken(
    std::vector<std::string> const& blob,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()));

enum class ManifestDisposition {
    Accepted = 0,  ///< Manifest is valid

    Stale,  ///< Sequence is too old

    BadMasterKey,  ///< The master key is not acceptable to us

    BadEphemeralKey,  ///< The ephemeral key is not acceptable to us

    Invalid,  ///< Timely, but invalid signature

    UntrustedCapacity,  ///< Unlisted and limit reached
};

inline std::string
to_string(ManifestDisposition m)
{
    switch (m)
    {
        case ManifestDisposition::Accepted:
            return "accepted";
        case ManifestDisposition::Stale:
            return "stale";
        case ManifestDisposition::BadMasterKey:
            return "badMasterKey";
        case ManifestDisposition::BadEphemeralKey:
            return "badEphemeralKey";
        case ManifestDisposition::Invalid:
            return "invalid";
        case ManifestDisposition::UntrustedCapacity:
            return "untrustedCapacity";
        default:
            return "unknown";
    }
}

/**
 * Whether a manifest counts against the 'untrusted' cache cap.
 *
 * Passed to `ManifestCache::applyManifest` with no default, so every caller
 * must choose. `Capped` is the safe, flood-resistant value; only listed or
 * configured keys should use `Uncapped`.
 */
enum class ManifestRateLimitCapPolicy : std::uint8_t {
    Capped,    ///< Subject to the untrusted cap (unlisted peer gossip)
    Uncapped,  ///< Bypasses the cap (listed/trusted or config manifests)
};

class DatabaseCon;

/**
 * Reads one ledger entry by keylet.
 *
 * ManifestCache reads manifests stored in the ledger through this function,
 * so this module does not depend on the ledger module. A caller passes a
 * function that calls ReadView::read on the ledger it means.
 */
using ManifestLedgerReader = std::function<std::shared_ptr<STLedgerEntry const>(Keylet const&)>;

/**
 * What ManifestCache::applyLedger found for the master keys it read.
 */
struct LedgerManifests
{
    /**
     * The number of ledger manifests that the cache newly accepted.
     */
    std::size_t accepted = 0;

    /**
     * The master keys given to applyLedger for which the cache holds a
     * manifest with a higher sequence than the ledger does.
     */
    std::vector<PublicKey> heldNewer;
};

/**
 * Remembers manifests with the highest sequence number.
 */
class ManifestCache
{
private:
    beast::Journal j_;
    std::shared_mutex mutable mutex_;

    /**
     * Active manifests stored by master public key.
     */
    HashMap<PublicKey, Manifest> map_;

    /**
     * Master public keys stored by current ephemeral public key.
     */
    HashMap<PublicKey, PublicKey> signingToMasterKeys_;

    /**
     * Current ML-DSA-44 signing keys stored by their validator reference
     * (validatorReference()). A key of another type has no entry.
     */
    HashMap<PublicKey, PublicKey> referenceToSigningKey_;

    std::atomic<std::uint32_t> seq_{0};

    /**
     * Master keys of cached manifests for validators this node does not list.
     *
     * One entry per capped key in `map_`; its size enforces the cap below.
     * A key is added when first cached under `Capped` and removed when it
     * becomes listed (see `promoteToTrusted`) or an `Uncapped` update arrives,
     * never re-added on de-listing. Uncapped keys are not tracked here.
     */
    HashSet<PublicKey> untrustedKeys_;

    /**
     * Maximum number of untrusted master keys kept in the cache.
     *
     * Once reached, a manifest for a brand-new unlisted key is rejected. Set
     * from the config, defaulting to @ref kMaxUntrustedCount.
     */
    std::size_t const maxUntrustedCount_;

    /**
     * Running count of manifests rejected because the untrusted cap was full.
     *
     * Drives throttled logging (see `kUntrustedRejectCount`). Atomic because
     * `applyManifest` may run concurrently.
     */
    std::atomic<std::uint64_t> untrustedRejectCount_{0};

    /**
     * Number of cap rejections between summary warnings.
     *
     * @see untrustedRejectCount_
     */
    static constexpr std::uint64_t kUntrustedRejectCount = 10000;

    /**
     * Ephemeral keys already probed against the ledger, and at which ledger.
     *
     * Bounds the reads driven by incoming validations to one per key per
     * ledger. A key that resolves does not come back here: the mapping then
     * lives in signingToMasterKeys_ and applyLedgerSigningKey() answers from
     * it before reaching this map.
     *
     * The keys come from peers, so the map has a hardened hash.
     *
     * Guarded by probedMutex_.
     */
    HardenedHashMap<PublicKey, std::uint32_t> probed_;
    std::mutex mutable probedMutex_;

    /**
     * The sequence of the ledger manifest that applyManifest() last refused
     * for a master key that applyLedger() read.
     *
     * A ledger manifest with that sequence is not verified again. The keys
     * are the master keys given to applyLedger() and the master keys of
     * map_.
     *
     * Guarded by mutex_.
     */
    HashMap<PublicKey, std::uint32_t> declined_;

public:
    /**
     * Ceiling on remembered ephemeral key probes before they are dropped.
     *
     * A cache of negatives, so dropping it costs at most one extra ledger
     * read per key.
     */
    static constexpr std::size_t kProbeLimit = 4096;

    /**
     * @param j Journal for logging.
     *
     * @param maxUntrustedCount Untrusted master keys to keep. Pass the
     *     configured value; defaults to @ref kMaxUntrustedCount. Taken as a
     *     parameter because this module cannot depend on the config.
     */
    explicit ManifestCache(
        beast::Journal j = beast::Journal(beast::Journal::getNullSink()),
        std::size_t maxUntrustedCount = kMaxUntrustedCount)
        : j_(j), maxUntrustedCount_(maxUntrustedCount)
    {
    }

    /**
     * A monotonically increasing number used to detect new manifests.
     */
    std::uint32_t
    sequence() const
    {
        return seq_.load();
    }

    /**
     * @return The number of cached master keys counted against the untrusted cap.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    [[nodiscard]] std::size_t
    untrustedKeyCount() const;

    /**
     * A key becomes exempt when it is listed (see `promoteToTrusted`) or when an
     * uncapped manifest for it is accepted, and stays exempt afterwards. A
     * rejected manifest, for example a stale or invalid one, exempts nothing. Every key
     * in `untrustedKeys_` is also in `map_`, so this never underflows.
     *
     * @return The number of cached master keys exempt from the untrusted cap.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    [[nodiscard]] std::size_t
    uncappedKeyCount() const;

    /**
     * @return The cap on untrusted master keys this cache enforces: the value
     *   passed to the constructor, which is the configured cap in production
     *   and defaults to `kMaxUntrustedCount`.
     */
    [[nodiscard]] std::size_t
    maxUntrustedCount() const
    {
        return maxUntrustedCount_;
    }

    /**
     * Returns master key's current signing key.
     *
     * @param pk Master public key
     *
     * @return pk if no known signing key from a manifest
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<PublicKey>
    getSigningKey(PublicKey const& pk) const;

    /**
     * Returns ephemeral signing key's master public key.
     *
     * @param pk Ephemeral signing public key
     *
     * @return pk if signing key is not in a valid manifest
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    PublicKey
    getMasterKey(PublicKey const& pk) const;

    /**
     * Returns the signing key that a validator reference names.
     *
     * @param reference A validator reference, as a proposal or a validation
     *     carries it in place of its signing key
     *
     * @return the ML-DSA-44 signing key of a current manifest whose
     *     validatorReference() is `reference`, or std::nullopt when no
     *     current manifest has it
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    [[nodiscard]] std::optional<PublicKey>
    getSigningKeyForm(PublicKey const& reference) const;

    /**
     * Returns master key's current manifest sequence.
     *
     * @return sequence corresponding to Master public key
     *   if configured or std::nullopt otherwise
     */
    std::optional<std::uint32_t>
    getSequence(PublicKey const& pk) const;

    /**
     * Returns domain claimed by a given public key
     *
     * @return domain corresponding to Master public key
     *   if present, otherwise std::nullopt
     */
    std::optional<std::string>
    getDomain(PublicKey const& pk) const;

    /**
     * Returns manifest corresponding to a given public key
     *
     * @return manifest corresponding to Master public key
     *   if present, otherwise std::nullopt
     */
    std::optional<std::string>
    getManifest(PublicKey const& pk) const;

    /**
     * Returns `true` if master key has been revoked in a manifest.
     *
     * @param pk Master public key
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    bool
    revoked(PublicKey const& pk) const;

    /**
     * Add manifest to cache.
     *
     * A brand-new unlisted key is rejected once the untrusted cap is full;
     * updates to a cached key and `Uncapped` manifests bypass the cap. The
     * caller decides `cap` before calling so the cache lock is not held while
     * consulting the validator list, which would risk a lock-ordering deadlock.
     *
     * @param m Manifest to add
     *
     * @param cap `Uncapped` skips the untrusted cap; use it for keys that are
     *     listed, configured, or loaded from the DB. Note `Uncapped` does not
     *     assert the key is currently trusted (a DB entry may predate a
     *     de-listing). Callers must state this explicitly so a manifest is
     *     never left uncapped by omission.
     *
     * @return `Accepted` if stored, `Stale` if superseded, `Invalid`/
     *         `BadEphemeralKey` if malformed, or `UntrustedCapacity` if the
     *         untrusted cap is full.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    ManifestDisposition
    applyManifest(Manifest m, ManifestRateLimitCapPolicy cap);

    /**
     * Stop counting a master key against the untrusted cap.
     *
     * Called when a cached untrusted key becomes listed, freeing its slot.
     * Idempotent and a no-op for keys that were never counted.
     *
     * @param pk Master public key that is now listed/trusted
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    promoteToTrusted(PublicKey const& pk);

    /**
     * Returns the sequence and serialized form of a held manifest.
     *
     * Unlike getManifest() and getSequence(), a revoked master key is
     * reported rather than skipped. Those two answer "what should I trust",
     * for which a revocation is correctly nothing; a caller republishing what
     * it holds needs the revocation most of all.
     *
     * @param pk Master public key
     *
     * @return the sequence and the serialized manifest, or nullopt if no
     *     manifest is held for `pk`
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<std::pair<std::uint32_t, std::string>>
    getRawManifest(PublicKey const& pk) const;

    /**
     * Ingest manifests published on-ledger.
     *
     * Reads keylet::manifest() for each supplied master key and for each
     * master key the cache holds a manifest of, reconstructs any manifest
     * found and feeds it through applyManifest(), so an on-chain manifest is
     * subject to exactly the same staleness, revocation and
     * key-reuse rules -- and the same signature check -- as one arriving by
     * peer gossip or in a published list. It is a third source of manifests,
     * not a more trusted one.
     *
     * Probes a known key set rather than scanning the ledger's transactions:
     * this costs one SHAMap read per key, and picks up manifests published in
     * ledgers this node never saw.
     *
     * The supplied keys are the caller's trusted master keys, so their
     * manifests are applied `Uncapped`. A manifest of a key that only the
     * cache holds is applied `Capped`, so the key stays counted against the
     * untrusted cap, and the key is not reported as held newer.
     *
     * Each entry is read once. A manifest that is not newer than the one
     * held, that is stored under a key that is not its master key, or that
     * applyManifest() refused at the same sequence before, is not verified.
     *
     * @param read Reads an entry from the ledger to probe
     * @param masterKeys Trusted master public keys to probe for, besides the
     *     master keys the cache holds
     *
     * @return the number of manifests newly accepted, and the keys of
     *     `masterKeys` for which the cache holds a newer manifest than the
     *     ledger
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    LedgerManifests
    applyLedger(ManifestLedgerReader const& read, HashSet<PublicKey> const& masterKeys);

    /**
     * Add a manifest received from a peer, unless the ledger holds a manifest
     * of the same master key that is not older.
     *
     * The ledger is read at most one time, and only for a manifest that is
     * newer than the one held for its master key, or that is `Uncapped` and
     * of a master key that the cache holds no manifest of. A `Capped`
     * manifest of a master key that the cache holds no manifest of gets no
     * read: applyLedger() reads the entry of that key after the cache holds
     * the key.
     *
     * When the ledger is read and the manifest at keylet::manifest() of the
     * master key of `m` has that master key, other bytes than `m` and a
     * sequence that is not below that of `m`, the ledger's manifest goes
     * through applyManifest() before `m`. When the result is `Accepted` or
     * `Stale`, `m` is not applied. So a revocation or a rotation that the
     * ledger holds is not replaced by an older manifest from a peer. In each
     * other case `m` goes through applyManifest().
     *
     * @param read Reads an entry from the ledger to check against
     * @param m Manifest received
     * @param policy The cap policy for `m` and for the ledger's manifest; see
     *     applyManifest()
     *
     * @return `Stale` if the cache now holds the ledger's manifest or a
     *     newer one, else the result of applyManifest() for `m`
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    [[nodiscard]] ManifestDisposition
    applyGossip(ManifestLedgerReader const& read, Manifest&& m, ManifestRateLimitCapPolicy policy);

    /**
     * Resolve an ephemeral signing key against a manifest published on-ledger.
     *
     * applyLedger() probes a known master key set, which cannot help a key
     * this node has no manifest for: the master key is exactly what is
     * missing. SetManifest writes a second copy of every manifest keyed by
     * its ephemeral key, so that case is one read rather than a search.
     *
     * Anything found is fed through applyManifest() `Capped`, so an on-chain
     * manifest faces the same signature check, the same staleness,
     * revocation and key-reuse rules, and the same untrusted cap as one
     * arriving by gossip. The ledger is a transport here, not an authority:
     * the answer is read back out of the cache rather than taken from the
     * ledger object, because applyManifest() may decline it.
     *
     * A key is probed at most once per ledger, and a key that resolves is
     * answered from the cache thereafter without any ledger read.
     *
     * @param read Reads an entry from the ledger to probe
     * @param ledgerSeq Sequence of the ledger `read` reads
     * @param signingKey Ephemeral public key to resolve
     *
     * @return the master key now associated with signingKey, if any
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<PublicKey>
    applyLedgerSigningKey(
        ManifestLedgerReader const& read,
        std::uint32_t ledgerSeq,
        PublicKey const& signingKey);

    /**
     * Populate manifest cache with manifests in database and config.
     *
     * @param dbCon Database connection with dbTable
     *
     * @param dbTable Database table
     *
     * @param rules The rules in force: a stored manifest is applied only when its keys are enabled
     *     under them
     *
     * @param configManifest Base64 encoded manifest for local node's
     *     validator keys
     *
     * @param configRevocation Base64 encoded validator key revocation
     *     from the config
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    bool
    load(
        DatabaseCon& dbCon,
        std::string const& dbTable,
        Rules const& rules,
        std::string const& configManifest,
        std::vector<std::string> const& configRevocation);

    /**
     * Populate manifest cache with manifests in database.
     *
     * @param dbCon Database connection with dbTable
     *
     * @param dbTable Database table
     *
     * @param rules The rules in force: a stored manifest is applied only when its keys are enabled
     *     under them
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    load(DatabaseCon& dbCon, std::string const& dbTable, Rules const& rules);

    /**
     * Save cached manifests to database.
     *
     * @param dbCon Database connection with `ValidatorManifests` table
     *
     * @param isTrusted Function that returns true if manifest is trusted
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    save(
        DatabaseCon& dbCon,
        std::string const& dbTable,
        std::function<bool(PublicKey const&)> const& isTrusted);

    /**
     * Invokes the callback once for every populated manifest.
     *
     * @note Do not call ManifestCache member functions from within the
     * callback. This can re-lock the mutex from the same thread, which is UB.
     * @note Do not write ManifestCache member variables from within the
     * callback. This can lead to data races.
     *
     * @param f Function called for each manifest
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    template <class Function>
    void
    forEachManifest(Function&& f) const
    {
        std::shared_lock const lock{mutex_};
        for (auto const& [_, manifest] : map_)
        {
            (void)_;
            f(manifest);
        }
    }

    /**
     * Invokes the callback once for every populated manifest.
     *
     * @note Do not call ManifestCache member functions from within the
     * callback. This can re-lock the mutex from the same thread, which is UB.
     * @note Do not write ManifestCache member variables from
     * within the callback. This can lead to data races.
     *
     * @param pf Pre-function called with the maximum number of times f will be
     *     called (useful for memory allocations)
     *
     * @param f Function called for each manifest
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    template <class PreFun, class EachFun>
    void
    forEachManifest(PreFun&& pf, EachFun&& f) const
    {
        std::shared_lock const lock{mutex_};
        pf(map_.size());
        for (auto const& [_, manifest] : map_)
        {
            (void)_;
            f(manifest);
        }
    }
};

}  // namespace xrpl
