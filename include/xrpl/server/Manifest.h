#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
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
 * Largest manifest with no dilithium or uov key, in decoded bytes.
 *
 *   A manifest has a fixed set of fields. Each is serialized as a field header
 *   (1-2 bytes), an optional length prefix (1 byte up to 192 bytes of body,
 *   2 bytes up to 12480, 3 bytes above), and the field body. Taking every
 *   field of a secp256k1 or Ed25519 manifest at its largest gives the maximum
 *   below.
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
 */
constexpr std::size_t kMaxClassicalManifestBytes = 358;

/**
 * The encoded form of @ref kMaxClassicalManifestBytes, in base64 characters.
 */
constexpr std::size_t kMaxClassicalManifestBase64 = base64::encodedSize(kMaxClassicalManifestBytes);

/**
 * Largest manifest with no uov key, in decoded bytes.
 *
 *   Taking every field at its largest, a dilithium master and signing key
 *   (1312 bytes each) with dilithium signatures (2420 bytes each), gives the
 *   maximum below.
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
 *   A manifest is held to it while Quantum is enabled and QuantumUOV is not:
 *   see maxManifestBytes.
 */
constexpr std::size_t kMaxDilithiumManifestBytes = 7616;

/**
 * The encoded form of @ref kMaxDilithiumManifestBytes, in base64 characters.
 */
constexpr std::size_t kMaxDilithiumManifestBase64 = base64::encodedSize(kMaxDilithiumManifestBytes);

/**
 * Largest manifest with no dilithium or uov key, with falcon keys, in decoded bytes.
 *
 *   Taking every field at its largest, a falcon master and signing key
 *   (897 bytes each) with falcon signatures (666 bytes each), gives the
 *   maximum below.
 *
 *       Field                    header + length + body = bytes
 *       sfVersion   (U16)           2          0      2      4
 *       sfSequence  (U32)           1          0      4      5
 *       sfPublicKey (897)           1          2    897    900
 *       sfSigningPubKey (897)       1          2    897    900
 *       sfSignature (666)           1          2    666    669
 *       sfMasterSignature (666)     2          2    666    670
 *       sfDomain    (128)           1          1    128    130
 *                                                        -----
 *                                                         3278
 *
 *   A list's manifest is held to it while QuantumFalcon is enabled and
 *   Quantum is not: see maxListedValidatorManifestBytes. The bound with
 *   Quantum is larger, so it holds a falcon manifest too.
 */
constexpr std::size_t kMaxFalconManifestBytes = 3278;

/**
 * Largest manifest with no uov key, with shrincs keys, in decoded bytes.
 *
 *   Taking every field at its largest, a SHRINCS master and signing key
 *   (49 bytes each) with stateless SHRINCS signatures (5777 bytes each, longer
 *   than every stateful one), gives the maximum below.
 *
 *       Field                     header + length + body = bytes
 *       sfVersion   (U16)            2          0      2      4
 *       sfSequence  (U32)            1          0      4      5
 *       sfPublicKey (49)             1          1     49     51
 *       sfSigningPubKey (49)         1          1     49     51
 *       sfSignature (5777)           1          2   5777   5780
 *       sfMasterSignature (5777)     2          2   5777   5781
 *       sfDomain    (128)            1          1    128    130
 *                                                         -----
 *                                                         11802
 *
 *   A list's manifest is held to it while QuantumShrincs is enabled: see
 *   maxListedValidatorManifestBytes. It is larger than the dilithium and
 *   falcon bounds, so it holds those manifests too.
 */
constexpr std::size_t kMaxShrincsManifestBytes = 11802;

/**
 * Largest manifest with no uov key, with sphincs keys, in decoded bytes.
 *
 *   Taking every field at its largest, a SLH-DSA-SHA2-128s master and
 *   signing key (33 bytes each) with SLH-DSA signatures (7856 bytes each),
 *   gives the maximum below.
 *
 *       Field                     header + length + body = bytes
 *       sfVersion   (U16)            2          0      2      4
 *       sfSequence  (U32)            1          0      4      5
 *       sfPublicKey (33)             1          1     33     35
 *       sfSigningPubKey (33)         1          1     33     35
 *       sfSignature (7856)           1          2   7856   7859
 *       sfMasterSignature (7856)     2          2   7856   7860
 *       sfDomain    (128)            1          1    128    130
 *                                                         -----
 *                                                         15928
 *
 *   A list's manifest is held to it while QuantumSphincs is enabled: see
 *   maxListedValidatorManifestBytes. It is larger than the dilithium and
 *   falcon bounds, so it holds those manifests too.
 */
constexpr std::size_t kMaxSphincsManifestBytes = 15928;

/**
 * Largest manifest, in decoded bytes.
 *
 *   The largest manifest has a uov master key and a uov signing key, each a
 *   46,593 byte key form with a 3 byte length prefix, and two 135 byte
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
 *   enabled, and to a smaller bound before: see maxManifestBytes.
 */
constexpr std::size_t kMaxManifestBytes = 96000;

/**
 * Largest validator manifest a validator list carries, in decoded bytes.
 *
 *   A list carries no manifest with a uov key: a validator's peers relay it.
 *   A manifest with a dilithium key is listed only while Quantum is enabled.
 *
 * @param quantumEnabled Whether Quantum is enabled.
 * @return @ref kMaxDilithiumManifestBytes with Quantum, else
 *         @ref kMaxClassicalManifestBytes.
 */
[[nodiscard]] constexpr std::size_t
maxListedValidatorManifestBytes(bool quantumEnabled)
{
    return quantumEnabled ? kMaxDilithiumManifestBytes : kMaxClassicalManifestBytes;
}

/**
 * Largest validator manifest a validator list carries, in decoded bytes, as
 * the overload without `falconEnabled`. A manifest with a falcon key is listed
 * only while QuantumFalcon is enabled.
 * A manifest with a shrincs key is listed only while QuantumShrincs is enabled.
 * A manifest with a sphincs key is listed only while QuantumSphincs is enabled.
 *
 * @param quantumEnabled Whether Quantum is enabled.
 * @param falconEnabled Whether QuantumFalcon is enabled.
 * @param shrincsEnabled Whether QuantumShrincs is enabled.
 * @param sphincsEnabled Whether QuantumSphincs is enabled.
 * @return @ref kMaxSphincsManifestBytes with QuantumSphincs, else
 *         @ref kMaxShrincsManifestBytes with QuantumShrincs, else
 *         @ref kMaxDilithiumManifestBytes with Quantum, else
 *         @ref kMaxFalconManifestBytes with QuantumFalcon, else
 *         @ref kMaxClassicalManifestBytes.
 */
[[nodiscard]] constexpr std::size_t
maxListedValidatorManifestBytes(
    bool quantumEnabled,
    bool falconEnabled,
    bool shrincsEnabled,
    bool sphincsEnabled)
{
    if (sphincsEnabled)
        return kMaxSphincsManifestBytes;
    if (shrincsEnabled)
        return kMaxShrincsManifestBytes;
    if (!quantumEnabled && falconEnabled)
        return kMaxFalconManifestBytes;
    return maxListedValidatorManifestBytes(quantumEnabled);
}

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
 * key rotation. A TMManifests message is bounded by its bytes, not by this
 * count: a sender splits its manifests over several messages.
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

/**
 * Whether the rules accept the keys of a validator's manifest.
 *
 * Without either amendment both keys are secp256k1 or Ed25519 keys. Quantum
 * adds dilithium keys: a dilithium master may sign for a secp256k1, Ed25519
 * or dilithium signing key, and a secp256k1 or Ed25519 master for a dilithium
 * signing key. QuantumUOV adds uov keys: a secp256k1, Ed25519 or dilithium
 * master may sign for a uov signing key, and a uov master signs only for a uov
 * signing key: it gives a classical signing key nothing.
 *
 * QuantumFalcon adds falcon keys, as Quantum adds dilithium keys.
 * QuantumShrincs adds shrincs keys, as QuantumFalcon adds falcon keys.
 * QuantumSphincs adds sphincs keys, as QuantumFalcon adds falcon keys.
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
 * @param quantumEnabled Whether Quantum is enabled.
 * @param uovEnabled Whether QuantumUOV is enabled.
 * @param falconEnabled Whether QuantumFalcon is enabled.
 * @param shrincsEnabled Whether QuantumShrincs is enabled.
 * @param sphincsEnabled Whether QuantumSphincs is enabled.
 * @return false when a key is of a type that is not accepted.
 */
[[nodiscard]] bool
manifestKeysEnabled(
    Manifest const& m,
    bool quantumEnabled,
    bool uovEnabled,
    bool falconEnabled,
    bool shrincsEnabled,
    bool sphincsEnabled);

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
 * @return @ref kMaxManifestBytes with QuantumUOV, else
 *         @ref kMaxDilithiumManifestBytes with Quantum, else
 *         @ref kMaxClassicalManifestBytes.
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
     * Guarded by mutex_ in exclusive mode.
     */
    HashMap<PublicKey, std::uint32_t> probed_;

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
