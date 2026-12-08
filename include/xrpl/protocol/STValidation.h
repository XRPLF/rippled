#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyForm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SOTemplate.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/tokens.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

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
     * Construct a STValidation from a peer from serialized data whose
     * sfSigningPubKey may be a validator reference.
     *
     * The object keeps the reference in sfSigningPubKey, so the signing hash
     * covers it. getSignerPublic() returns the signing key that the reference
     * names, and the signature verifies with that key.
     *
     * @param sit Iterator over serialized data
     * @param lookupNodeID As in the constructor above; called with the
     *                     signing key, never with the reference
     * @param resolveReference Invocable with signature
     *                         std::optional<PublicKey>(PublicKey const&),
     *                         called with a validator reference and
     *                         returning the signing key it names, or
     *                         std::nullopt when it names none
     * @param options Options controlling deserialization
     *
     * @note Throws if the object is not valid, and if a validator reference
     *       names no signing key
     */
    template <class LookupNodeID, class ResolveReference>
    STValidation(
        SerialIter& sit,
        LookupNodeID&& lookupNodeID,
        ResolveReference&& resolveReference,
        DeserializeOptions options);

    /**
     * Construct, sign and trust a new STValidation issued by this node.
     *
     * @param signTime When the validation is signed
     * @param publicKey The current signing public key
     * @param secretKey The current signing secret key
     * @param nodeID ID corresponding to node's public master key
     * @param f callback function to "fill" the validation with necessary data
     * @param reference validatorReference(pk), to write to sfSigningPubKey in
     *                  place of pk; std::nullopt writes pk
     */
    template <typename F>
    STValidation(
        NetClock::time_point signTime,
        PublicKey const& pk,
        SecretKey const& sk,
        NodeID const& nodeID,
        F&& f,
        std::optional<PublicKey> const& reference = std::nullopt);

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
           << " base58: " << toBase58(TokenType::NodePublic, getSignerPublic());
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
          [](PublicKey const&) { return std::optional<PublicKey>{}; },
          options)
{
}

template <class LookupNodeID, class ResolveReference>
STValidation::STValidation(
    SerialIter& sit,
    LookupNodeID&& lookupNodeID,
    ResolveReference&& resolveReference,
    DeserializeOptions options)
    : STObject(deserializeInCanonicalOrder(sit))
    , signingPubKey_([this, &resolveReference] -> PublicKey {
        auto const spk = getFieldVL(sfSigningPubKey);

        if (isValidatorReference(makeSlice(spk)))
        {
            auto const key = resolveReference(PublicKey{makeSlice(spk)});
            if (!key ||
                !isKeyAllowed(*key, KeyRole::ValidatorSigning, EnabledAlgorithms::compiled()))
                Throw<std::runtime_error>("Unresolved validator reference in validation");
            return *key;
        }

        if (!isKeyAllowed(makeSlice(spk), KeyRole::ValidatorSigning, EnabledAlgorithms::compiled()))
            Throw<std::runtime_error>("Invalid public key in validation");

        return PublicKey{makeSlice(spk)};
    }())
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
 * @param reference validatorReference(pk), to write to sfSigningPubKey in
 *                  place of pk; std::nullopt writes pk
 */
template <typename F>
STValidation::STValidation(
    NetClock::time_point signTime,
    PublicKey const& pk,
    SecretKey const& sk,
    NodeID const& nodeID,
    F&& f,
    std::optional<PublicKey> const& reference)
    : STObject(validationFormat(), sfValidation)
    , signingPubKey_(pk)
    , nodeID_(nodeID)
    , seenTime_(signTime)
{
    XRPL_ASSERT(
        nodeID_.isNonZero(),
        "xrpl::STValidation::STValidation(PublicKey, SecretKey) : nonzero "
        "node");

    // First, set our own public key:
    if (!isKeyAllowed(pk, KeyRole::ValidatorSigning, EnabledAlgorithms::compiled()))
        logicError("The algorithm of this key cannot sign validations");

    if (reference && reference != validatorReference(pk))
        logicError("Validation reference does not name the signing key");

    setFieldVL(sfSigningPubKey, reference ? reference->slice() : pk.slice());
    setFieldU32(sfSigningTime, signTime.time_since_epoch().count());

    // Perform additional initialization
    f(*this);

    // Finally, sign the validation and mark it as trusted:
    setFlag(kVfFullyCanonicalSig);
    setFieldVL(sfSignature, signDigest(pk, sk, getSigningHash()));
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
