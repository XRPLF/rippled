#include <xrpld/app/consensus/RCLCxPeerPos.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace xrpl {

// Used to construct received proposals
RCLCxPeerPos::RCLCxPeerPos(
    PublicKey const& publicKey,
    Slice const& signature,
    UInt256 const& suppression,
    Proposal const& proposal,  // trivially copyable
    std::shared_ptr<Blob const> keyForm)
    : publicKey_(publicKey)
    , keyForm_(std::move(keyForm))
    , suppression_(suppression)
    , proposal_(proposal)
{
    // The maximum allowed size of a signature is a stateless SHRINCS signature's,
    // the longest; we verify this elsewhere, but we want to be extra careful here:
    XRPL_ASSERT(
        !signature.empty() && signature.size() <= PublicKey::kShrincsStatelessSignatureSize,
        "xrpl::RCLCxPeerPos::RCLCxPeerPos : valid signature size");

    if (!signature.empty() && signature.size() <= PublicKey::kShrincsStatelessSignatureSize)
        signature_.assign(signature.begin(), signature.end());
}

bool
RCLCxPeerPos::checkSign() const
{
    if (keyForm_)
    {
        // A uov key signs the 32 byte signing hash.
        auto const hash = proposal_.signingHash();
        return pq::verify(makeSlice(*keyForm_), Slice(hash.data(), hash.size()), signature());
    }
    return verifyDigest(publicKey(), proposal_.signingHash(), signature(), false);
}

json::Value
RCLCxPeerPos::getJson() const
{
    auto ret = proposal().getJson();

    if (publicKey().size() != 0u)
        ret[jss::peer_id] = toNodePublicText(publicKey());

    return ret;
}

UInt256
proposalUniqueId(
    UInt256 const& proposeHash,
    UInt256 const& previousLedger,
    std::uint32_t proposeSeq,
    NetClock::time_point closeTime,
    Slice const& publicKey,
    Slice const& signature)
{
    Serializer s(512);
    s.addBitString(proposeHash);
    s.addBitString(previousLedger);
    s.add32(proposeSeq);
    s.add32(closeTime.time_since_epoch().count());
    s.addVL(publicKey);
    s.addVL(signature);

    return s.getSHA512Half();
}

}  // namespace xrpl
