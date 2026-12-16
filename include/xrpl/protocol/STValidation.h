#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SOTemplate.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace xrpl {

// Validation flags

// This is a full (as opposed to a partial) validation
constexpr std::uint32_t kVfFullValidation = 0x00000001;

// The signature is fully canonical
constexpr std::uint32_t kVfFullyCanonicalSig = 0x80000000;

class STValidation final : public STObject, public CountedObject<STValidation>
{
    bool trusted_ = false;

    /**
     * Determines the validity of the signature in this validation; unseated
     * optional if we haven't yet checked it, a boolean otherwise.
     */
    mutable std::optional<bool> valid_;

    /**
     * The public key associated with the key used to sign this validation
     */
    PublicKey const signingPubKey_;

    // The uov key form that a validator reference in signingPubKey_ names:
    // null for every other key, and for a reference with no current manifest.
    std::shared_ptr<Blob const> const signingKeyForm_;

    NodeID nodeID_;  ///< The ID of the validator that issued this validation; setNodeID updates it.

    NetClock::time_point seenTime_;

public:
    /**
     * @struct DeserializeOptions
     * @brief Options controlling deserialization of a STValidation.

     * @var DeserializeOptions::checkSignature
     * Whether to verify the data was signed properly
     */
    struct DeserializeOptions
    {
        bool checkSignature;
    };

    /**
     * Construct a STValidation from a peer from serialized data.
     *
     * @param sit Iterator over serialized data
     * @param lookupNodeID Invocable with signature
     *                        NodeID(PublicKey const&)
     *                     used to find the Node ID based on the public key
     *                     that signed the validation. For manifest based
     *                     validators, this should be the NodeID of the master
     *                     public key.
     * @param options Options controlling deserialization
     *
     * @note Throws if the object is not valid. This includes fields that are
     *       not in canonical order: xrpld always serializes validations in
     *       canonical order, so other orders come only from a faulty or
     *       malicious peer. Rejecting them also keeps a validation's raw bytes,
     *       and so its suppression key, unique.
     */
    template <class LookupNodeID>
    STValidation(SerialIter& sit, LookupNodeID&& lookupNodeID, DeserializeOptions options);

    /**
     * Construct a STValidation from a peer from serialized data, resolving a
     * uov validator reference to the key form that verifies it.
     *
     * @param sit Iterator over serialized data
     * @param lookupNodeID As for the constructor above.
     * @param lookupKeyForm Invocable with signature
     *                         std::shared_ptr<Blob const>(PublicKey const&)
     *                      called only for a uov validator reference: the key
     *                      form of the current manifest whose signing key it
     *                      is, or null.
     * @param options Options controlling deserialization
     *
     * @note Throws if the object is not valid
     */
    template <class LookupNodeID, class LookupKeyForm>
    STValidation(
        SerialIter& sit,
        LookupNodeID&& lookupNodeID,
        LookupKeyForm&& lookupKeyForm,
        DeserializeOptions options);

    /**
     * Construct, sign and trust a new STValidation issued by this node.
     *
     * @param signTime When the validation is signed
     * @param publicKey The current signing public key
     * @param secretKey The current signing secret key
     * @param nodeID ID corresponding to node's public master key
     * @param f callback function to "fill" the validation with necessary data
     */
    template <typename F>
    STValidation(
        NetClock::time_point signTime,
        PublicKey const& pk,
        SecretKey const& sk,
        NodeID const& nodeID,
        F&& f);

    /**
     * Construct, sign and trust a new STValidation issued by this node,
     * signed by a signer that holds the secret key.
     *
     * @param signTime When the validation is signed
     * @param pk The current signing public key
     * @param signDigest Signs the validation's signing hash with the
     *     secret key of `pk`
     * @param nodeID ID corresponding to node's public master key
     * @param f callback function to "fill" the validation with necessary data
     */
    template <typename F>
    STValidation(
        NetClock::time_point signTime,
        PublicKey const& pk,
        std::function<Buffer(UInt256 const&)> const& signDigest,
        NodeID const& nodeID,
        F&& f);

    // Hash of the validated ledger
    [[nodiscard]] UInt256
    getLedgerHash() const;

    // Hash of consensus transaction set used to generate ledger
    [[nodiscard]] UInt256
    getConsensusHash() const;

    [[nodiscard]] NetClock::time_point
    getSignTime() const;

    [[nodiscard]] NetClock::time_point
    getSeenTime() const noexcept;

    [[nodiscard]] PublicKey const&
    getSignerPublic() const noexcept;

    [[nodiscard]] NodeID const&
    getNodeID() const noexcept;

    /**
     * The uov key form that a validator reference resolved to.
     *
     * @return null for a key that is not a validator reference, and for a
     *         reference with no current manifest when the validation was read.
     */
    [[nodiscard]] std::shared_ptr<Blob const> const&
    getSigningKeyForm() const noexcept;

    /**
     * Whether this validation carries a good signature.
     *
     * Reports false if the signature cannot be checked at all, so a caller
     * cannot tell that apart from a bad signature. Either way the validation is
     * unusable, and the reason is logged. Only a computed answer is remembered.
     */
    [[nodiscard]] bool
    isValid() const noexcept;

    [[nodiscard]] bool
    isFull() const noexcept;

    [[nodiscard]] bool
    isTrusted() const noexcept;

    [[nodiscard]] UInt256
    getSigningHash() const;

    void
    setTrusted();

    void
    setUntrusted();

    void
    setSeen(NetClock::time_point s);

    /**
     * Set the NodeID the validation is stored under once its trust is decided.
     *
     * @param nodeID NodeID derived from the master public key a manifest maps the signer to
     */
    void
    setNodeID(NodeID const& nodeID);

    [[nodiscard]] Blob
    getSerialized() const;

    [[nodiscard]] Blob
    getSignature() const;

    [[nodiscard]] std::string
    render() const
    {
        std::stringstream ss;
        ss << "validation: " << " ledger_hash: " << getLedgerHash()
           << " consensus_hash: " << getConsensusHash()
           << " sign_time: " << to_string(getSignTime())
           << " seen_time: " << to_string(getSeenTime())
           << " signer_public_key: " << getSignerPublic() << " node_id: " << getNodeID()
           << " is_valid: " << isValid() << " is_full: " << isFull()
           << " is_trusted: " << isTrusted() << " signing_hash: " << getSigningHash()
           << " node_public_key: " << toNodePublicText(getSignerPublic());
        return ss.str();
    }

private:
    static SOTemplate const&
    validationFormat();

    /**
     * Deserializes a validation and applies the validation format to it.
     *
     * @param sit The serialized validation
     * @return The deserialized object
     *
     * @note Throws if the object is not valid, including if its fields are not
     *       in canonical order
     */
    static STObject
    deserializeInCanonicalOrder(SerialIter& sit);

    STBase*
    copy(std::size_t n, void* buf) const override;
    STBase*
    move(std::size_t n, void* buf) override;

    friend class detail::STVar;
};

template <class LookupNodeID>
STValidation::STValidation(SerialIter& sit, LookupNodeID&& lookupNodeID, DeserializeOptions options)
    : STValidation(
          sit,
          std::forward<LookupNodeID>(lookupNodeID),
          [](PublicKey const&) { return std::shared_ptr<Blob const>{}; },
          options)
{
}

template <class LookupNodeID, class LookupKeyForm>
STValidation::STValidation(
    SerialIter& sit,
    LookupNodeID&& lookupNodeID,
    LookupKeyForm&& lookupKeyForm,
    DeserializeOptions options)
    : STObject(deserializeInCanonicalOrder(sit))
    , signingPubKey_([this] {
        auto const spk = getFieldVL(sfSigningPubKey);

        // Validations are signed with a key of an algorithm that has the
        // ValidatorSigning role, or with a uov key named by its validator
        // reference. Mixed sets are expected during the rolling upgrade.
        // Ed25519 has never been valid for validations and is still rejected.
        if (!isKeyAllowed(
                makeSlice(spk), KeyRole::ValidatorSigning, EnabledAlgorithms::compiled()) &&
            !pq::isValidatorReference(makeSlice(spk)))
            Throw<std::runtime_error>("Invalid public key in validation");

        return PublicKey{makeSlice(spk)};
    }())
    , signingKeyForm_(
          pq::isValidatorReference(signingPubKey_.slice()) ? lookupKeyForm(signingPubKey_)
                                                           : std::shared_ptr<Blob const>{})
    , nodeID_(lookupNodeID(signingPubKey_))
{
    if (options.checkSignature && !isValid())
    {
        JLOG(debugLog().error()) << "Invalid signature in validation: "
                                 << getJson(JsonOptions::Values::None);
        Throw<std::runtime_error>("Invalid signature in validation");
    }

    XRPL_ASSERT(nodeID_.isNonZero(), "xrpl::STValidation::STValidation(SerialIter) : nonzero node");
}

/**
 * Construct, sign and trust a new STValidation issued by this node.
 *
 * @param signTime When the validation is signed
 * @param publicKey The current signing public key
 * @param secretKey The current signing secret key
 * @param nodeID ID corresponding to node's public master key
 * @param f callback function to "fill" the validation with necessary data
 */
template <typename F>
STValidation::STValidation(
    NetClock::time_point signTime,
    PublicKey const& pk,
    SecretKey const& sk,
    NodeID const& nodeID,
    F&& f)
    : STValidation(
          signTime,
          pk,
          [&pk, &sk](UInt256 const& digest) { return xrpl::signDigest(pk, sk, digest); },
          nodeID,
          std::forward<F>(f))
{
}

template <typename F>
STValidation::STValidation(
    NetClock::time_point signTime,
    PublicKey const& pk,
    std::function<Buffer(UInt256 const&)> const& signDigest,
    NodeID const& nodeID,
    F&& f)
    : STObject(validationFormat(), sfValidation)
    , signingPubKey_(pk)
    , nodeID_(nodeID)
    , seenTime_(signTime)
{
    XRPL_ASSERT(
        nodeID_.isNonZero(),
        "xrpl::STValidation::STValidation(PublicKey, SecretKey) : nonzero "
        "node");

    // First, set our own public key. Only an algorithm with the
    // ValidatorSigning role and a uov validator reference are valid for
    // signing validations; Ed25519 has never been supported here.
    if (!isKeyAllowed(pk, KeyRole::ValidatorSigning, EnabledAlgorithms::compiled()) &&
        !pq::isValidatorReference(pk.slice()))
        logicError("The algorithm of this key cannot sign validations");

    setFieldVL(sfSigningPubKey, pk.slice());
    setFieldU32(sfSigningTime, signTime.time_since_epoch().count());

    // Perform additional initialization
    f(*this);

    // Finally, sign the validation and mark it as trusted:
    setFlag(kVfFullyCanonicalSig);
    setFieldVL(sfSignature, signDigest(getSigningHash()));
    setTrusted();

    // Check to ensure that all required fields are present.
    for (auto const& e : validationFormat())
    {
        if (e.style() == SoeRequired && !isFieldPresent(e.sField()))
            logicError("Required field '" + e.sField().getName() + "' missing from validation.");
    }

    // We just signed this, so it should be valid.
    valid_ = true;
}

inline PublicKey const&
STValidation::getSignerPublic() const noexcept
{
    return signingPubKey_;
}

inline NodeID const&
STValidation::getNodeID() const noexcept
{
    return nodeID_;
}

inline std::shared_ptr<Blob const> const&
STValidation::getSigningKeyForm() const noexcept
{
    return signingKeyForm_;
}

inline bool
STValidation::isTrusted() const noexcept
{
    return trusted_;
}

inline void
STValidation::setTrusted()
{
    trusted_ = true;
}

inline void
STValidation::setUntrusted()
{
    trusted_ = false;
}

inline void
STValidation::setSeen(NetClock::time_point s)
{
    seenTime_ = s;
}

inline void
STValidation::setNodeID(NodeID const& nodeID)
{
    XRPL_ASSERT(nodeID.isNonZero(), "xrpl::STValidation::setNodeID : nonzero node");
    nodeID_ = nodeID;
}

}  // namespace xrpl
