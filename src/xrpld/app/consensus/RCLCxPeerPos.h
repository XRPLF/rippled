#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/hash/hash_append.h>
#include <xrpl/consensus/ConsensusProposal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/UintTypes.h>

#include <boost/container/static_vector.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace xrpl {

/**
 * A peer's signed, proposed position for use in RCLConsensus.
 *
 * Carries a ConsensusProposal signed by a peer. Provides value semantics
 * but manages shared storage of the peer position internally.
 */
class RCLCxPeerPos
{
public:
    //< The type of the proposed position
    using Proposal = ConsensusProposal<NodeID, UInt256, UInt256>;

    /**
     * Constructor
     *
     * Constructs a signed peer position.
     *
     * @param publicKey Public key of the peer
     * @param signature Signature provided with the proposal
     * @param suppress Unique id used for hash router suppression
     * @param proposal The consensus proposal
     * @param keyForm The uov key form that a validator reference in
     *        `publicKey` names; null for every other key
     */

    RCLCxPeerPos(
        PublicKey const& publicKey,
        Slice const& signature,
        UInt256 const& suppress,
        Proposal const& proposal,  // trivially copyable
        uov::SharedKeyForm keyForm = {});

    /**
     * Verify the signing hash of the proposal
     *
     * @return Whether the signature is valid, or uov::Verdict::Unchecked when
     *         the uov signing key could not be expanded.
     */
    [[nodiscard]] uov::Verdict
    checkSign() const;

    /**
     * Signature of the proposal (not necessarily verified)
     */
    Slice
    signature() const
    {
        return {signature_.data(), signature_.size()};
    }

    /**
     * Public key of peer that sent the proposal
     */
    PublicKey const&
    publicKey() const
    {
        return publicKey_;
    }

    /**
     * Unique id used by hash router to suppress duplicates
     */
    UInt256 const&
    suppressionID() const
    {
        return suppression_;
    }

    Proposal const&
    proposal() const
    {
        return proposal_;
    }

    /**
     * JSON representation of proposal
     */
    json::Value
    getJson() const;

    std::string
    render() const
    {
        return proposal_.render();
    }

private:
    PublicKey publicKey_;
    // Shared by the copies of this position, so the key form is not copied with it.
    uov::SharedKeyForm keyForm_;
    UInt256 suppression_;
    Proposal proposal_;
    // A uov signature, the longest: a secp256k1 signature takes at most 72 bytes.
    boost::container::static_vector<std::uint8_t, maxSignatureSize(EnabledAlgorithms::compiled())>
        signature_;

    template <class Hasher>
    void
    hash_append(Hasher& h) const  // NOLINT(readability-identifier-naming)
    {
        using beast::hash_append;
        hash_append(h, HashPrefix::Proposal);
        hash_append(h, proposal().proposeSeq());
        hash_append(h, proposal().closeTime());
        hash_append(h, proposal().prevLedger());
        hash_append(h, proposal().position());
    }
};

/**
 * Calculate a unique identifier for a signed proposal.
 *
 * The identifier is based on all the fields that contribute to the signature,
 * as well as the signature itself. The "last closed ledger" field may be
 * omitted, but the signer will compute the signature as if this field was
 * present. Recipients of the proposal will inject the last closed ledger in
 * order to validate the signature. If the last closed ledger is left out, then
 * it is considered as all zeroes for the purposes of signing.
 *
 * @param proposeHash The hash of the proposed position
 * @param previousLedger The hash of the ledger the proposal is based upon
 * @param proposeSeq Sequence number of the proposal
 * @param closeTime Close time of the proposal
 * @param publicKey Signer's public key
 * @param signature Proposal signature
 */
UInt256
proposalUniqueId(
    UInt256 const& proposeHash,
    UInt256 const& previousLedger,
    std::uint32_t proposeSeq,
    NetClock::time_point closeTime,
    Slice const& publicKey,
    Slice const& signature);

}  // namespace xrpl
