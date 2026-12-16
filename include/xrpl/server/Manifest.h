#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl {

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
    trust. Manifests for untrusted validators are held in two capped tiers
    (see UntrustedTier) so peer gossip cannot grow the cache without bound;
    trusted validators are not capped and their entries are never evicted, so
    a stored revocation for one is permanent. An untrusted entry can be evicted
    from probation, and a revocation held there is lost with it.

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

    /**
     * The key form of a uov master key; null for every other key type.
     *
     * A PublicKey holds a uov key as its 33 byte validator reference, so
     * masterKey is that reference and the key form, which verifies the
     * master signature, is kept here. It is shared, so a caller that needs
     * the 46,593 byte form holds it without a copy.
     */
    std::shared_ptr<Blob const> masterKeyForm;

    /**
     * The key form of a uov signing key; null for every other key type.
     */
    std::shared_ptr<Blob const> signingKeyForm;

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
     *
     * @param signingKeyExpanded When not null and the signing key is a uov
     *        key form, receives the expansion its check used, so the caller
     *        can keep the key without expanding it again.
     * @param masterKeyExpanded The same for the master key.
     */
    [[nodiscard]] bool
    verify(
        pq::ExpandedKey* signingKeyExpanded = nullptr,
        pq::ExpandedKey* masterKeyExpanded = nullptr) const;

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

/**
 * Largest manifest whose keys are of the algorithms in `enabled`, in decoded
 * bytes. A uov key is not a row of the key algorithm table, so no set has
 * it: see @ref kMaxManifestBytes.
 *
 *   A manifest has a fixed set of fields. Each is serialized as a field header
 *   (1-2 bytes), an optional length prefix (1 byte for these sizes), and the
 *   field body. Taking every field at its largest gives the maximum, so
 *   anything larger cannot be a valid manifest. The largest public key and the
 *   largest signature are those of the algorithms in `enabled`. With the
 *   algorithms that need no amendment:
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
 * @param enabled The algorithms a key of the manifest can have.
 * @return The size in bytes.
 */
[[nodiscard]] constexpr std::size_t
maxManifestBytes(EnabledAlgorithms enabled)
{
    auto const publicKey = maxPublicKeySize(enabled);
    auto const signature = maxSignatureSize(enabled);
    return 4 + 5 + (2 * (2 + publicKey)) + (2 + signature) + (3 + signature) + 130;
}

static_assert(maxManifestBytes(EnabledAlgorithms::alwaysEnabled()) == 358);

// A length prefix is 1 byte for a body of 192 bytes or fewer.
static_assert(
    maxPublicKeySize(EnabledAlgorithms::compiled()) <= 192 &&
    maxSignatureSize(EnabledAlgorithms::compiled()) <= 192);

/**
 * Largest manifest with no uov key, in decoded bytes: a secp256k1 or Ed25519
 * manifest with every field at its largest.
 */
constexpr std::size_t kMaxClassicalManifestBytes =
    maxManifestBytes(EnabledAlgorithms::alwaysEnabled());

/**
 * The encoded form of @ref kMaxClassicalManifestBytes, in base64 characters.
 */
constexpr std::size_t kMaxClassicalManifestBase64 = base64::encodedSize(kMaxClassicalManifestBytes);

/**
 * Largest manifest, in decoded bytes.
 *
 *   The largest manifest has a uov master key and a uov signing key, each a
 *   46,593 byte key form with a 3 byte length prefix (1 byte up to 192 bytes
 *   of body, 2 bytes up to 12480, 3 bytes above), and two 135 byte
 *   signatures:
 *
 *       Field                    header + length + body = bytes
 *       sfVersion   (U16)           2          0      2      4
 *       sfSequence  (U32)           1          0      4      5
 *       sfPublicKey (46593)         1          3  46593  46597
 *       sfSigningPubKey (46593)     1          3  46593  46597
 *       sfSignature (135)           1          1    135    137
 *       sfMasterSignature (135)     2          1    135    138
 *       sfDomain    (128)           1          1    128    130
 *                                                        -----
 *                                                        93608
 *
 *   This bound leaves room above that; anything larger is refused before it
 *   is parsed. A peer's manifest is held to it only while QuantumUOV is
 *   enabled, and to @ref kMaxClassicalManifestBytes before: see
 *   maxManifestBytes(Rules const&).
 */
constexpr std::size_t kMaxManifestBytes = 96000;

/**
 * Largest validator manifest a validator list carries, in decoded bytes.
 *
 *   A list carries no manifest with a uov key: a validator's peers relay it.
 */
constexpr std::size_t kMaxListedValidatorManifestBytes = kMaxClassicalManifestBytes;

/**
 * Largest a valid manifest can be, in base64 characters.
 *
 *   base64 encodes 3 bytes as 4 characters, so this is the encoded form of
 *   @ref kMaxManifestBytes. Callers that receive a base64 manifest should
 *   reject anything longer than this before decoding, to avoid allocating
 *   memory for an oversized input.
 */
constexpr std::size_t kMaxManifestBase64 = base64::encodedSize(kMaxManifestBytes);

/**
 * Default number of live untrusted manifests to store in cache and allowed
 * in one Manifest message.
 *
 * Bounds unlisted validators two ways. In the cache, this many keys may hold
 * a live slot; the rest wait in probation, which is bounded separately (see
 * @ref kProbationMultiplier). In a TMManifests message, this many are sent
 * and processed, so a peer sending its whole cache cannot force unbounded
 * work.
 *
 * Operators can override this with `[overlay] max_untrusted_count`. Both users
 * read the configured value and fall back to this default.
 */
constexpr std::size_t kMaxUntrustedCount = 300;

/**
 * Probation keys kept per live slot.
 *
 * Probation is LRU, refreshed by each validation. Once full, a new key is
 * admitted only if its signing key has validated within the liveness window.
 * Sized above live because honest keys wait here while live is full.
 */
constexpr std::size_t kProbationMultiplier = 4;

/**
 * Unknown signers remembered per live slot.
 *
 * Lets a manifest that arrives after its key's validation enter live at
 * once. Entries are small, so this is sized to outlive that gap.
 */
constexpr std::size_t kRecentValidatorsMultiplier = 10;

/**
 * Default number of trusted manifests allowed in a Manifest message.
 * Not used atm while creating the message, but used to calculate the higher limit on
 * received message size. Introduced to maintain consistency. Future implementation
 * will use this limit.
 *
 * Trusted manifests are never dropped: every one this node holds is sent, and
 * every one received is processed, since dropping one would delay a validator
 * key rotation. A TMManifests message is bounded by its bytes, not by this
 * count: a sender splits its manifests over several messages.
 * Operators can override this with `[overlay] max_trusted_count`.
 */
constexpr std::size_t kMaxTrustedCount = 300;

/**
 * Minimum time between relayed updates to one untrusted key.
 *
 * Legitimate key rotations are days apart. Bounds the network-wide relayed
 * untrusted-update rate to at most N per interval. An update inside the
 * interval is stored but not relayed until the key next validates after the
 * interval. Revocations are exempt.
 */
constexpr std::chrono::seconds kUntrustedUpdateMinInterval{60};

/**
 * How recently an untrusted key must have signed a valid validation to be
 * considered active. Also bounds how long a validation seen before its
 * manifest is remembered.
 */
constexpr std::chrono::seconds kLivenessWindow{3600};

/**
 * Minimum time between sweeps of the live untrusted tier.
 */
constexpr std::chrono::seconds kUntrustedSweepMinInterval{10};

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
 * A key field holds a key a PublicKey holds, or a uov key form, which the
 * manifest names by its validator reference and keeps in masterKeyForm or
 * signingKeyForm.
 *
 * @param s Serialized manifest string
 * @param journal Where a parse error is logged
 * @param maxBytes Largest manifest accepted: @ref kMaxManifestBytes, or
 *        a smaller bound such as maxManifestBytes gives
 *
 * @return `std::nullopt` if string is invalid
 *
 * @note This does not verify manifest signatures.
 * `Manifest::verify` should be called after constructing manifest.
 */
/** @{ */
std::optional<Manifest>
deserializeManifest(Slice s, beast::Journal journal, std::size_t maxBytes = kMaxManifestBytes);

inline std::optional<Manifest>
deserializeManifest(
    std::string const& s,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()),
    std::size_t maxBytes = kMaxManifestBytes)
{
    return deserializeManifest(makeSlice(s), journal, maxBytes);
}

template <class T>
std::optional<Manifest>
deserializeManifest(
    std::vector<T> const& v,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()),
    std::size_t maxBytes = kMaxManifestBytes)
    requires(std::is_same_v<T, char> || std::is_same_v<T, unsigned char>)
{
    return deserializeManifest(makeSlice(v), journal, maxBytes);
}

/**
 * Constructs Manifest from an STObject holding its fields.
 *
 * @param st The manifest object, as carried in sfManifest
 * @param journal Journal for logging
 * @param maxBytes Largest manifest accepted, as for the serialized form
 *
 * @return `std::nullopt` if the object is not a valid manifest
 */
inline std::optional<Manifest>
deserializeManifest(
    STObject const& st,
    beast::Journal journal = beast::Journal(beast::Journal::getNullSink()),
    std::size_t maxBytes = kMaxManifestBytes)
{
    Serializer s;
    st.add(s);
    return deserializeManifest(makeSlice(s.peekData()), journal, maxBytes);
}
/** @} */

/**
 * Rebuild the manifest a ltMANIFEST ledger entry mirrors.
 *
 * SetManifest writes the manifest's fields, signatures included, into the
 * entry, so the rebuilt manifest is the one its keys signed. A uov key is
 * held there as its key form, and the manifest names it by its validator
 * reference, as deserializeManifest does.
 *
 * @param sle The ltMANIFEST entry
 * @param journal Journal for logging
 *
 * @return `std::nullopt` if the entry does not hold a valid manifest
 *
 * @note This does not verify manifest signatures.
 */
std::optional<Manifest>
manifestFromLedgerEntry(STLedgerEntry const& sle, beast::Journal journal);

class Rules;

/**
 * Whether the rules accept the keys of a validator's manifest.
 *
 * Without QuantumUOV both keys are secp256k1 or Ed25519 keys. With it, a
 * secp256k1 or Ed25519 master may sign for a uov signing key, and a uov
 * master signs only for a uov signing key: it gives a classical signing key
 * nothing.
 *
 * @param m The manifest.
 * @param rules The rules in force for manifests.
 * @return false when a key is of a type the rules do not accept.
 */
[[nodiscard]] bool
validatorKeysEnabled(Manifest const& m, Rules const& rules);

/**
 * Whether the keys of a manifest are accepted, as validatorKeysEnabled.
 *
 * @param m The manifest.
 * @param uovEnabled Whether QuantumUOV is enabled.
 * @return false when a key is of a type that is not accepted.
 */
[[nodiscard]] bool
manifestKeysEnabled(Manifest const& m, bool uovEnabled);

/**
 * The validator reference of a manifest's uov master key, read from its first
 * fields without parsing the rest: sfSequence (after sfVersion, when present),
 * then sfPublicKey.
 *
 * Lets a caller refuse a long manifest that cannot be a configured uov
 * publisher's before it parses up to @ref kMaxManifestBytes.
 *
 * @param serialized The serialized manifest.
 * @return The reference of the master key form, or std::nullopt when the
 *         master key is not a uov key form or the bytes do not start as a
 *         manifest's do.
 */
[[nodiscard]] std::optional<PublicKey>
manifestMasterReference(Slice const& serialized);

/**
 * Largest manifest a peer may send under the rules, in decoded bytes.
 *
 * @param rules The rules of the last validated ledger.
 * @return The bound.
 */
[[nodiscard]] std::size_t
maxManifestBytes(Rules const& rules);
/**
 * The fields of a manifest before it is signed: @p masterKey delegates to
 * @p signingKey at @p sequence, with an optional domain.
 *
 * Both signatures cover @ref manifestSigningData of the returned object. Set
 * them as sfSignature and sfMasterSignature, then serialize.
 *
 * @param masterKey The validator's or publisher's master public key
 * @param signingKey The ephemeral key the manifest delegates to
 * @param sequence The manifest sequence; a newer manifest has a larger one
 * @param domain The domain to carry, or empty for none
 * @return sfPublicKey, sfSigningPubKey, sfSequence and, when not empty,
 *         sfDomain, without any signature
 * @throws std::invalid_argument if @p sequence is the revocation sequence,
 *         @p signingKey equals @p masterKey, or @p domain is not empty and
 *         not a properly formed TOML domain
 */
STObject
makeManifestFields(
    PublicKey const& masterKey,
    PublicKey const& signingKey,
    std::uint32_t sequence,
    std::string const& domain = {});

/**
 * The fields of a revocation before it is signed: @p masterKey at the
 * largest sequence, with no signing key.
 *
 * @param masterKey The master public key being revoked
 * @return sfPublicKey and sfSequence set to the largest value, without the
 *         master signature
 */
STObject
makeRevocationFields(PublicKey const& masterKey);

/**
 * The bytes a manifest's signatures cover: HashPrefix::Manifest followed by
 * the fields without the signatures.
 *
 * @param fields An unsigned manifest or revocation, as
 *        @ref makeManifestFields or @ref makeRevocationFields returns it
 * @return The bytes sfMasterSignature covers, and sfSignature when the
 *         manifest has a signing key
 */
Blob
manifestSigningData(STObject const& fields);

/**
 * A manifest signed by both keys.
 *
 * Each signature is made with the key its secret derives, of the type of the
 * public key it belongs to, so a secret that does not match its public key
 * gives a manifest that fails verify().
 *
 * @param masterKey The master public key
 * @param masterSecret The secret key of @p masterKey; signs sfMasterSignature
 * @param signingKey The ephemeral key the manifest delegates to
 * @param signingSecret The secret key of @p signingKey; signs sfSignature
 * @param sequence The manifest sequence; a newer manifest has a larger one
 * @param domain The domain to carry, or empty for none
 * @return The serialized manifest, as `Manifest::serialized` holds it
 * @throws std::invalid_argument as @ref makeManifestFields throws it
 */
std::string
makeManifest(
    PublicKey const& masterKey,
    SecretKey const& masterSecret,
    PublicKey const& signingKey,
    SecretKey const& signingSecret,
    std::uint32_t sequence,
    std::string const& domain = {});

/**
 * A revocation of @p masterKey signed by it.
 *
 * The signature is made with the key @p masterSecret derives, of the type of
 * @p masterKey, so a secret that does not match it gives a revocation that
 * fails verify().
 *
 * @param masterKey The master public key being revoked
 * @param masterSecret The secret key of @p masterKey
 * @return The serialized manifest, as `Manifest::serialized` holds it
 */
std::string
makeRevocation(PublicKey const& masterKey, SecretKey const& masterSecret);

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

    UntrustedCapacity,  ///< New unlisted key refused at the probation cap

    AcceptedProbation,  ///< Valid; stored locally, not relayed

    UntrustedThrottled,  ///< Valid; stored locally, relay deferred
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
        case ManifestDisposition::AcceptedProbation:
            return "acceptedProbation";
        case ManifestDisposition::UntrustedThrottled:
            return "untrustedThrottled";
        default:
            return "unknown";
    }
}

/**
 * Tier of a cached manifest for an unlisted key.
 *
 * `Probation` entries are held locally only: never relayed and never sent to
 * connecting peers. A signature-valid validation from the key's signing key
 * promotes it to `Live`, which is relayed and served like any other manifest.
 */
enum class UntrustedTier : std::uint8_t { Probation, Live };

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

    std::atomic<std::uint32_t> seq_{0};

    /**
     * Expanded uov signing keys of current manifests, by master public key.
     *
     * Held for keys not counted against the untrusted cap, so the keys of
     * listed and configured validators stay expanded while their manifests
     * are current (pq::retainExpandedKey).
     */
    HashMap<PublicKey, pq::ExpandedKey> expandedKeys_;

    /**
     * Expanded uov master keys of current manifests, by master public key:
     * held as @ref expandedKeys_ is, so a listed validator's next manifest
     * does not expand its master key again.
     */
    HashMap<PublicKey, pq::ExpandedKey> expandedMasterKeys_;

    /**
     * Per-key state for a cached manifest of an unlisted validator.
     *
     * `lastAccepted` is when the key's manifest was last relayed (or first
     * cached); `relayPending` marks a stored update the throttle held back.
     * `lastUse` is atomic so `noteKeyUse` can store it under the shared lock.
     * `lruPos` is valid only while `tier == Probation`, and `lastPlaced` is
     * the `lastUse` value that position reflects; it is written only under
     * the unique lock.
     */
    struct UntrustedKeyState
    {
        UntrustedTier tier;
        Stopwatch::time_point lastAccepted;
        bool relayPending{};
        std::atomic<Stopwatch::rep> lastUse;
        std::list<PublicKey>::iterator lruPos;
        Stopwatch::time_point lastPlaced;

        UntrustedKeyState(UntrustedTier t, Stopwatch::time_point now)
            : tier{t}, lastAccepted{now}, lastUse{now.time_since_epoch().count()}, lastPlaced{now}
        {
        }
    };

    /**
     * Tier state of cached manifests for validators this node does not list.
     *
     * One entry per capped key in `map_`. A key is added when first cached
     * under `Capped` and removed when it becomes listed (see
     * `promoteToTrusted`), an `Uncapped` update arrives, or it is evicted.
     * Never re-added on de-listing. Uncapped keys are not tracked here.
     */
    HashMap<PublicKey, UntrustedKeyState> untrustedKeys_;

    /**
     * Probation keys by `lastUse`, oldest first. Bounded by
     * `maxProbationCount()`. A key's position may lag its `lastUse` by up
     * to `kUntrustedSweepMinInterval`: `noteKeyUse` moves it only that often
     * while the live tier is full, to keep the write lock off the
     * validation path.
     */
    std::list<PublicKey> probationOrder_;

    /**
     * Number of `untrustedKeys_` entries in the live tier.
     */
    std::size_t liveUntrustedCount_ = 0;

    /**
     * Maximum number of untrusted master keys in the live tier.
     *
     * Live demotes stale keys; probation holds @ref kProbationMultiplier
     * times this many and displaces its oldest entry when full. Set from the
     * config, defaulting to @ref kMaxUntrustedCount.
     */
    std::size_t const maxUntrustedCount_;

    std::size_t
    maxProbationCount() const
    {
        return maxUntrustedCount_ * kProbationMultiplier;
    }

    std::size_t
    maxRecentValidators() const
    {
        return maxUntrustedCount_ * kRecentValidatorsMultiplier;
    }

    /**
     * Running count of live-slot requests the sweep could not satisfy.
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
     * Guarded by mutex_ in exclusive mode.
     */
    HashMap<PublicKey, std::uint32_t> probed_;

    /**
     * When the live tier was last swept. Guarded by the unique lock.
     */
    std::optional<Stopwatch::time_point> lastSweep_;

    /**
     * Lifetime tier transitions and relay decisions. Guarded by the unique
     * lock.
     */
    std::uint64_t promotedTotal_ = 0;
    std::uint64_t demotedTotal_ = 0;
    std::uint64_t probationEvictedTotal_ = 0;
    std::uint64_t throttledTotal_ = 0;
    std::uint64_t deferredRelayTotal_ = 0;

    Stopwatch& clock_;

    struct RecentValidator
    {
        Stopwatch::time_point seen;
        std::list<PublicKey>::iterator lruPos;
    };

    /**
     * Signing keys of valid validations whose manifest is not cached yet.
     *
     * Guarded by `recentMutex_`, taken alone or inside `mutex_`, never the
     * other way round.
     * Bounded by `maxRecentValidators()`, oldest first in `recentOrder_`.
     */
    std::mutex mutable recentMutex_;
    HashMap<PublicKey, RecentValidator> recentValidators_;
    std::list<PublicKey> recentOrder_;

    /**
     * Whether `signingKey` signed a valid validation within `kLivenessWindow`.
     * Takes `recentMutex_`; must not be called with `mutex_` held.
     */
    bool
    recentlyValidated(PublicKey const& signingKey, Stopwatch::time_point now) const;

    /**
     * Record a valid validation from a signing key with no cached manifest.
     * Takes `recentMutex_`; must not be called with `mutex_` held.
     */
    void
    noteUnknownSigner(PublicKey const& signingKey, Stopwatch::time_point now);

    /**
     * Remove a manifest from `map_` and `signingToMasterKeys_`.
     * Requires the unique lock.
     */
    void
    eraseManifest(PublicKey const& masterKey);

    /**
     * Drop a key's tier entry, adjusting `liveUntrustedCount_` or
     * `probationOrder_`. The manifest itself stays in `map_`. Requires the
     * unique lock.
     */
    void
    eraseUntrusted(HashMap<PublicKey, UntrustedKeyState>::iterator it);

    /**
     * Evict the oldest probation keys entirely until the tier is within
     * `maxProbationCount()`. Call after inserting into `probationOrder_`.
     */
    void
    trimProbation(std::unique_lock<std::shared_mutex> const& lock);

    /**
     * Ensure a live slot exists, sweeping first if the sweep interval has
     * elapsed.
     *
     * @return true if `liveUntrustedCount_ < maxUntrustedCount_` on return.
     */
    bool
    liveSlotAvailable(Stopwatch::time_point now, std::unique_lock<std::shared_mutex> const& lock);

    /**
     * Demote stale live keys to probation at their `lastUse` position,
     * trimming the probation tier if over the cap. Bumps `seq_` if anything
     * changed.
     */
    void
    sweepLive(Stopwatch::time_point now, std::unique_lock<std::shared_mutex> const& lock);

    /**
     * Tier occupancy suffix for log lines.
     */
    std::string
    tierCounts(std::unique_lock<std::shared_mutex> const& lock) const;

    /**
     * Cached sequence for `pk`, or 0 if absent.
     */
    std::uint32_t
    cachedSeq(PublicKey const& pk, std::unique_lock<std::shared_mutex> const& lock) const;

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
     * @param maxUntrustedCount Untrusted master keys to keep per tier. Pass
     *     the configured value; defaults to @ref kMaxUntrustedCount. Taken as
     *     a parameter because this module cannot depend on the config.
     *
     * @param clock Clock for the update throttle, liveness window, and sweep
     *     interval. Tests inject a `TestStopwatch`.
     */
    explicit ManifestCache(
        beast::Journal j = beast::Journal(beast::Journal::getNullSink()),
        std::size_t maxUntrustedCount = kMaxUntrustedCount,
        Stopwatch& clock = stopwatch())
        : j_(j), maxUntrustedCount_(maxUntrustedCount), clock_(clock)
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
     * Returns the uov key form that a validator reference names.
     *
     * @param pk A signing key: a validator reference, or any other key
     *
     * @return The key form the current manifest whose signing key is `pk`
     *     holds, shared and not copied; null when no current manifest has
     *     that signing key, or when it is not a uov key.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::shared_ptr<Blob const>
    getSigningKeyForm(PublicKey const& pk) const;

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
     * A brand-new `Capped` key lands in probation (displacing the oldest
     * probation entry when full), or directly in the live tier if its signing
     * key recently signed a valid validation. Updates to a tiered key are
     * always stored, but relayed at most once per
     * @ref kUntrustedUpdateMinInterval: an update inside the interval is
     * held back until the key next validates after it (see `noteKeyUse`).
     * Revocations are exempt. `Uncapped` manifests bypass all of this. The
     * caller decides `cap` before calling so the cache lock is not held while
     * consulting the validator list, which would risk a lock-ordering
     * deadlock.
     *
     * @param m Manifest to add
     *
     * @param cap `Uncapped` skips the untrusted tiers; use it for keys that
     *     are listed, configured, or loaded from the DB. Note `Uncapped` does
     *     not assert the key is currently trusted (a DB entry may predate a
     *     de-listing). Callers must state this explicitly so a manifest is
     *     never left uncapped by omission.
     *
     * @return `Accepted` if stored and eligible for relay,
     *         `AcceptedProbation` if stored locally only, `UntrustedThrottled`
     *         if stored with relay deferred, `Stale` if superseded, or
     *         `Invalid`/`BadEphemeralKey` if malformed.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    ManifestDisposition
    applyManifest(Manifest m, ManifestRateLimitCapPolicy cap);

    /**
     * Record a signature-valid validation from an unlisted signing key.
     *
     * Refreshes liveness of a live key and releases its deferred relay once
     * @ref kUntrustedUpdateMinInterval has passed; promotes a probation key
     * to live when a slot is available; remembers an unknown signing key so
     * its manifest is admitted live on arrival. The caller has already
     * verified the validation's signature.
     *
     * @param signingKey Signing key of the validation
     *
     * @return The serialized manifest if this call promoted the key or
     *     released a deferred relay, so the caller can relay it once;
     *     otherwise `std::nullopt`.
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::optional<std::string>
    noteKeyUse(PublicKey const& signingKey);

    /**
     * Stop tracking a master key in the untrusted tiers.
     *
     * Called when a cached untrusted key becomes listed, freeing its slot.
     * Idempotent and a no-op for keys that were never tracked.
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
     * Reads keylet::manifest() for each supplied master key, reconstructs any
     * manifest found and feeds it through applyManifest(), so an on-chain
     * manifest is subject to exactly the same staleness, revocation and
     * key-reuse rules -- and the same signature check -- as one arriving by
     * peer gossip or in a published list. It is a third source of manifests,
     * not a more trusted one.
     *
     * Probes a known key set rather than scanning the ledger's transactions:
     * this costs one SHAMap read per key, and picks up manifests published in
     * ledgers this node never saw.
     *
     * The keys are the caller's trusted master keys, so the manifests found
     * are applied `Uncapped`.
     *
     * @param read Reads an entry from the ledger to probe
     * @param masterKeys Master public keys to probe for
     *
     * @return the number of manifests newly accepted
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    std::size_t
    applyLedger(ManifestLedgerReader const& read, HashSet<PublicKey> const& masterKeys);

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
     * Stop keeping a master key's uov signing key expanded.
     *
     * Called when a validator stops being trusted, so the expansion of a
     * de-listed validator's key is freed. Its proposals and validations then
     * expand the key for each check. Idempotent.
     *
     * @param pk Master public key that is no longer trusted
     */
    void
    releaseExpandedKey(PublicKey const& pk);

    /**
     * Populate manifest cache with manifests in database and config.
     *
     * @param dbCon Database connection with dbTable
     *
     * @param dbTable Database table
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
        std::string const& configManifest,
        std::vector<std::string> const& configRevocation);

    /**
     * Populate manifest cache with manifests in database.
     *
     * @param dbCon Database connection with dbTable
     *
     * @param dbTable Database table
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    load(DatabaseCon& dbCon, std::string const& dbTable);

    /**
     * Save cached manifests to database.
     *
     * @param dbCon Database connection with `ValidatorManifests` table
     *
     * @param shouldSave Function that returns true if the manifest for this
     *        master key should be saved
     *
     * @par Thread Safety
     *
     * May be called concurrently
     */
    void
    save(
        DatabaseCon& dbCon,
        std::string const& dbTable,
        std::function<bool(PublicKey const&)> const& shouldSave);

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
     * @param f Function called for each manifest with its untrusted tier, or
     *     `std::nullopt` for keys not tracked in the untrusted tiers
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
        for (auto const& [masterKey, manifest] : map_)
        {
            std::optional<UntrustedTier> tier;
            if (auto const it = untrustedKeys_.find(masterKey); it != untrustedKeys_.end())
                tier = it->second.tier;
            f(manifest, tier);
        }
    }
};

}  // namespace xrpl
